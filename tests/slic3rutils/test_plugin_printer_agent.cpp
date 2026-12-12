#include <boost/filesystem/path.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/file_status.hpp>
#include <boost/log/trivial.hpp>
#include <catch2/catch_all.hpp>

#include "catch2/catch_message.hpp"
#include "slic3r/Utils/bambu_networking.hpp"
#include <ios>
#include <slic3r/plugin/PluginManager.hpp>
#include <slic3r/plugin/PluginAuditManager.hpp>
#include <slic3r/plugin/PythonInterpreter.hpp>
#include <slic3r/plugin/PythonPluginBridge.hpp>
#include <slic3r/plugin/PythonPluginInterface.hpp>
#include <slic3r/Utils/IPrinterAgent.hpp>
#include <slic3r/GUI/Jobs/Job.hpp>
#include <slic3r/GUI/Jobs/PrinterAgentHandoffJob.hpp>
#include <libslic3r/LifecycleEvents.hpp>
#include <libslic3r/Utils.hpp>

#include <pybind11/embed.h>
#include <pybind11/pybind11.h>

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>

#include <atomic>
#include <chrono>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include "plugin_test_utils.hpp"
#include "test_utils.hpp"
#include <pybind11/pytypes.h>
#include <pybind11/eval.h>
#include <pybind11/gil.h>
#include <pybind11/cast.h>

namespace py = pybind11;
using namespace Slic3r;

namespace {

// The interpreter and its audit hook live for the whole test process, and install_hook() captures
// only the data_dir() that existed when Python first started. Keep every printer-agent test under
// one process-lifetime parent and grant that parent once, so snapshot and marker access does not
// depend on which test started the interpreter.
const boost::filesystem::path& handoff_audit_parent()
{
    static const ScopedTemporaryDir parent{"orca-handoff-audit"};
    return parent.path();
}

struct PrinterAgentDataDir
{
    boost::filesystem::path dir      = handoff_audit_parent() / boost::filesystem::unique_path("%%%%-%%%%-%%%%");
    std::string             previous = data_dir();

    PrinterAgentDataDir()
    {
        boost::filesystem::create_directories(dir);
        set_data_dir(dir.string());
    }

    ~PrinterAgentDataDir()
    {
        set_data_dir(previous);
        boost::system::error_code ec;
        boost::filesystem::remove_all(dir, ec);
    }
};

// Same idiom as ScopedPluginManager in test_plugin_lifecycle.cpp: the trampolines refuse to call
// into Python unless PythonInterpreter::instance() reports initialized. Only the manager is torn
// down here; the interpreter is finalized once per test process by PythonInterpreterRunEnd in
// slic3rutils_tests_main.cpp.
struct ScopedPluginManager
{
    // Before initialize(): the interpreter creates {data_dir}/python/packages and {data_dir}/log,
    // which would otherwise land in the working directory.
    PrinterAgentDataDir python_data_dir;
    bool initialized = PluginManager::instance().initialize();

    ScopedPluginManager()
    {
        if (!initialized)
            return;
        // Global roots are never removed. Grant the stable parent once, not each test's data_dir.
        static bool audit_parent_granted = false;
        if (!audit_parent_granted) {
            PluginAuditManager::instance().add_global_allowed_root(handoff_audit_parent());
            audit_parent_granted = true;
        }
    }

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
const std::string OPERATIONS[] = {"get_agent_info", "disconnect_printer", "start_discovery", "get_user_selected_machine",
                                  "get_filament_sync_mode", "install_device_cert", "start_local_print", "request_bind_ticket",
                                  "get_printer_web_url", "print_dialog_mode", "send_dialog_mode"};

// What NetworkAgent answers when no printer agent is set.
void check_answers_like_no_agent(IPrinterAgent& agent)
{
    std::string ticket = "untouched";

    CHECK(agent.get_agent_info().id.empty());
    CHECK(agent.disconnect_printer() == -1);
    CHECK_FALSE(agent.start_discovery(true, false));
    CHECK(agent.get_user_selected_machine().empty());
    CHECK(agent.get_filament_sync_mode() == FilamentSyncMode::none);
    CHECK(agent.print_dialog_mode() == DialogMode::orca);
    CHECK(agent.send_dialog_mode() == DialogMode::orca);
    CHECK_NOTHROW(agent.install_device_cert("dev", true));
    CHECK(agent.start_local_print(PrintParams{}, nullptr, nullptr) == -1);
    CHECK(agent.request_bind_ticket(&ticket) == -1);
    CHECK(ticket == "untouched");
    CHECK(agent.get_printer_web_url("dev").empty());
}

std::string define_all(const std::string& signature_tail, const std::string& statement)
{
    std::string body;
    for (const std::string& operation : OPERATIONS)
        body += "    def " + operation + "(self" + signature_tail + "): " + statement + "\n";
    return body;
}

} // namespace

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

    CHECK(agent->command_xyz_abs("dev", 1, false) == 7);
    CHECK(agent->command_set_nozzle("dev", 200, 2, true) == 8);
    CHECK(agent->command_ams_refresh_rfid("dev", -1, 0, 3, false) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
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
                            "    def disconnect_printer(self): return 7\n"
                            "    def start_discovery(self, start, sending): return start and not sending\n"
                            "    def get_user_selected_machine(self): return 'machine'\n"
                            "    def get_filament_sync_mode(self): return orca.printer_agent.FilamentSyncMode.Pull\n"
                            "    def get_printer_web_url(self, dev_id): return 'http://' + dev_id\n"
                            "    def print_dialog_mode(self): return orca.printer_agent.DialogMode.Takeover\n"
                            "    def send_dialog_mode(self): return orca.printer_agent.DialogMode.Takeover\n"
                            "    def request_bind_ticket(self): return (3, 'ticket')\n"
                            "    def bind_detect(self, dev_ip, sec_link, detect):\n"
                            "        detect.dev_id = dev_ip\n"
                            "        return 0\n");
    REQUIRE(agent.agent);

    std::string  ticket;
    detectResult detect;

    CHECK(agent->get_agent_info().id == "id");
    CHECK(agent->disconnect_printer() == 7);
    CHECK(agent->start_discovery(true, false));
    CHECK(agent->get_user_selected_machine() == "machine");
    CHECK(agent->get_filament_sync_mode() == FilamentSyncMode::pull);
    CHECK(agent->get_printer_web_url("printer") == "http://printer");
    CHECK(agent->print_dialog_mode() == DialogMode::takeover);
    CHECK(agent->send_dialog_mode() == DialogMode::takeover);
    CHECK(agent->request_bind_ticket(&ticket) == 3);
    CHECK(ticket == "ticket");
    CHECK(agent->bind_detect("192.168.0.2", "secure", detect) == 0);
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
        first            = agent->disconnect_printer();
        second           = agent->disconnect_printer();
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
        result = agent->disconnect_printer();
    }
    CHECK(result == 5);
}

namespace {

struct HandoffCtl : GUI::Job::Ctl
{
    std::atomic<bool> canceled{false};

    void update_status(int, const std::string&) override {}
    bool was_canceled() const override { return canceled; }
    void clear_percent() override {}
    void show_error_info(const std::string&, int, const std::string&, const std::string&) override {}
    std::future<void> call_on_main_thread(std::function<void()> fn) override
    {
        fn();
        std::promise<void> done;
        done.set_value();
        return done.get_future();
    }
};

constexpr std::chrono::milliseconds TEST_CANCEL_GRACE{200};

struct ScopedTempDir
{
    boost::filesystem::path path;

    explicit ScopedTempDir(const boost::filesystem::path& base = boost::filesystem::temp_directory_path())
        : path(base / boost::filesystem::unique_path("orca-handoff-%%%%-%%%%"))
    {
        boost::filesystem::create_directories(path);
    }

    ~ScopedTempDir()
    {
        boost::system::error_code ec;
        boost::filesystem::remove_all(path, ec);
    }
};

void write_file(const boost::filesystem::path& path, const std::string& contents)
{
    boost::nowide::ofstream out(path.string(), std::ios::binary | std::ios::trunc);
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    out.close();
    if (!out)
        throw std::runtime_error("failed to write test file");
}

std::string read_file(const boost::filesystem::path& path)
{
    boost::nowide::ifstream in(path.string(), std::ios::binary);
    if (!in)
        throw std::runtime_error("failed to open test file");
    std::string contents{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (in.bad())
        throw std::runtime_error("failed to read test file");
    return contents;
}

PrintParams handoff_params(ScopedTempDir& temp)
{
    const auto source = temp.path / "plate.gcode.3mf";
    write_file(source, "3mf");
    PrintParams params{};
    params.filename = source.string();
    return params;
}

std::string handoff_signal(const std::string& device_id)
{
    return std::string(PRINTER_AGENT_HANDOFF_SUBMIT_PREFIX) + device_id;
}

struct HandoffLifecycleRecorder
{
    std::mutex                         mutex;
    std::vector<LifecycleEvent>        events;
    std::vector<LifecycleEventContext> contexts;
    std::vector<std::function<void()>> pending;

    void record(LifecycleEvent event, const LifecycleEventContext& ctx)
    {
        std::lock_guard<std::mutex> lock(mutex);
        events.push_back(event);
        contexts.push_back(ctx);
    }

    void queue(std::function<void()> fn)
    {
        std::lock_guard<std::mutex> lock(mutex);
        pending.push_back(std::move(fn));
    }

    std::vector<LifecycleEvent> events_snapshot()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return events;
    }

    std::vector<LifecycleEventContext> contexts_snapshot()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return contexts;
    }

    std::vector<std::function<void()>> take_pending()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return std::move(pending);
    }
};

boost::filesystem::path write_plugin_source(const std::string& key, const std::string& source)
{
    const boost::filesystem::path dir = boost::filesystem::path(Slic3r::data_dir()) / "orca_plugins" / key;
    boost::filesystem::create_directories(dir);
    boost::nowide::ofstream out((dir / (key + ".py")).string(), std::ios::binary);
    out << source;
    if (!out.good())
        throw std::runtime_error("failed to write plugin fixture");
    return dir;
}

int run_print_handoff(const Agent&                              agent,
                      HandoffCtl&                               ctl,
                      const std::shared_ptr<std::atomic<bool>>& call_running = std::make_shared<std::atomic<bool>>(true))
{
    ScopedTempDir temp;
    GUI::PrinterAgentHandoffJob job(GUI::PrinterAgentHandoffJob::Action::print, handoff_params(temp), agent.agent, call_running,
                                    TEST_CANCEL_GRACE);
    py::gil_scoped_release nogil;
    job.process(ctl);
    return job.result();
}

// The caller must have released the GIL: the agent runs on the job's own thread.
int run_handoff(const Agent&                        agent,
                GUI::PrinterAgentHandoffJob::Action action,
                HandoffCtl&                         ctl,
                PrintParams                         params = {})
{
    const auto call_running = std::make_shared<std::atomic<bool>>(true);
    GUI::PrinterAgentHandoffJob job(action, std::move(params), agent.agent, call_running, TEST_CANCEL_GRACE);
    job.process(ctl);
    return job.result();
}

struct ScopedLifecycleHook
{
    explicit ScopedLifecycleHook(LifecycleHookFn hook) { set_lifecycle_hook_fn(std::move(hook)); }
    ~ScopedLifecycleHook() { set_lifecycle_hook_fn(nullptr); }
};

} // namespace

TEST_CASE("A print handoff returns what the agent returns", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    HandoffCtl ctl;
    SECTION("submitted") {
        auto agent = make_agent("    def start_local_print(self, params, update_fn, cancel_fn): return 0\n");
        CHECK(run_print_handoff(agent, ctl) == 0);
    }
    SECTION("closed by the user") {
        auto agent = make_agent("    def start_local_print(self, params, update_fn, cancel_fn): return -18\n");
        CHECK(run_print_handoff(agent, ctl) == BAMBU_NETWORK_ERR_CANCELED);
    }
    SECTION("raised") {
        auto agent = make_agent("    def start_local_print(self, params, update_fn, cancel_fn): raise RuntimeError('boom')\n");
        CHECK(run_print_handoff(agent, ctl) == -1);
    }
    SECTION("canceled by the host") {
        auto agent = make_agent("    def start_local_print(self, params, update_fn, cancel_fn):\n"
                                "        while not cancel_fn(): __import__('time').sleep(0.01)\n"
                                "        return -18\n");
        ctl.canceled = true;
        CHECK(run_print_handoff(agent, ctl) == BAMBU_NETWORK_ERR_CANCELED);
    }
}

TEST_CASE("A print handoff that never runs does not block the next one", "[PluginPrinterAgent]")
{
    const auto call_running = std::make_shared<std::atomic<bool>>(true);
    {
        // As when cancel_all() drops the queued job: no process(), no finalize().
        GUI::PrinterAgentHandoffJob job(GUI::PrinterAgentHandoffJob::Action::print, PrintParams{}, nullptr, call_running);
    }
    CHECK_FALSE(call_running->load());
}

TEST_CASE("A canceled print handoff is not waited for past its grace period", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_agent("    release = __import__('threading').Event()\n"
                            "    def start_local_print(self, params, update_fn, cancel_fn):\n"
                            "        type(self).release.wait()\n"
                            "        return 0\n");
    REQUIRE(agent.agent);
    const auto capability = std::dynamic_pointer_cast<PluginCapabilityInterface>(agent.agent);
    REQUIRE(capability);

    HandoffCtl ctl;
    ctl.canceled            = true;
    const auto call_running = std::make_shared<std::atomic<bool>>(true);
    const auto start        = std::chrono::steady_clock::now();
    CHECK(run_print_handoff(agent, ctl, call_running) == BAMBU_NETWORK_ERR_CANCELED);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
    // The agent has not returned, so a second handoff must not start yet.
    CHECK(call_running->load());

    agent.instance.attr("release").attr("set")();
    {
        py::gil_scoped_release nogil;
        for (int i = 0; i < 500 && (capability->ref_count() > 0 || call_running->load()); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(capability->ref_count() == 0);
    CHECK_FALSE(call_running->load());
}

TEST_CASE("A handoff keeps a private 3MF copy for the whole agent call", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    REQUIRE_FALSE(Slic3r::data_dir().empty());
    // The agent's own reads are audited. Put its marker files under the stable, granted data root
    // so the test exercises the same access path as a real plugin, not a permission denial.
    ScopedTempDir markers{boost::filesystem::path(Slic3r::data_dir())};
    ScopedTempDir temp;
    const auto    original   = temp.path / "plate.gcode.3mf";
    const auto    entered    = markers.path / "entered";
    const auto    entered_tmp = markers.path / "entered.tmp";
    const auto    release    = markers.path / "release";
    write_file(original, "original-3mf");

    const std::string entered_tmp_literal = py::repr(py::str(entered_tmp.string())).cast<std::string>();
    const std::string entered_literal     = py::repr(py::str(entered.string())).cast<std::string>();
    const std::string release_literal     = py::repr(py::str(release.string())).cast<std::string>();
    auto agent = make_agent("    def start_local_print(self, params, update_fn, cancel_fn):\n"
                            "        import os, time\n"
                            "        with open(" + entered_tmp_literal + ", 'w') as f:\n"
                            "            f.write(params.filename)\n"
                            "        os.replace(" + entered_tmp_literal + ", " + entered_literal + ")\n"
                            "        while not os.path.exists(" + release_literal + "):\n"
                            "            time.sleep(0.01)\n"
                            "        self.copy_path = params.filename\n"
                            "        self.seen = open(params.filename, 'rb').read()\n"
                            "        return 0\n");
    REQUIRE(agent.agent);

    PrintParams params{};
    params.filename = original.string();
    const auto call_running = std::make_shared<std::atomic<bool>>(true);
    HandoffCtl ctl;
    GUI::PrinterAgentHandoffJob job(GUI::PrinterAgentHandoffJob::Action::print, params, agent.agent, call_running,
                                    TEST_CANCEL_GRACE);

    std::thread worker([&] { job.process(ctl); });
    std::string copy_path;
    {
        py::gil_scoped_release nogil;
        for (int i = 0; i < 500 && !boost::filesystem::exists(entered); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (boost::filesystem::exists(entered)) {
            copy_path = read_file(entered);
            // Replace the plater's export target while the agent is still inside the call.
            write_file(original, "replaced");
        }
        write_file(release, "");
        // Join without the GIL: the agent needs it to finish reading and return.
        worker.join();
    }

    REQUIRE_FALSE(copy_path.empty());
    CHECK(copy_path != original.string());
    CHECK(job.result() == 0);
    CHECK(read_file(original) == "replaced");
    CHECK(agent.instance.attr("copy_path").cast<std::string>() == copy_path);
    CHECK(agent.instance.attr("seen").cast<std::string>() == "original-3mf");
    for (int i = 0; i < 100 && boost::filesystem::exists(copy_path); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK_FALSE(boost::filesystem::exists(copy_path));
}

TEST_CASE("A handoff that cannot copy the 3MF does not call the agent", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    ScopedTempDir temp;
    auto agent = make_agent("    def start_local_print(self, params, update_fn, cancel_fn):\n"
                            "        self.called = True\n"
                            "        return 0\n");
    REQUIRE(agent.agent);

    PrintParams params{};
    params.filename = (temp.path / "missing.gcode.3mf").string();
    HandoffCtl ctl;
    int        result = 0;
    {
        py::gil_scoped_release nogil;
        result = run_handoff(agent, GUI::PrinterAgentHandoffJob::Action::print, ctl, params);
    }
    CHECK(result == -1);
    CHECK_FALSE(py::hasattr(agent.instance, "called"));
}

TEST_CASE("A handoff file keeps its own copy and removes it when released", "[PluginPrinterAgent]")
{
    ScopedDataDir data_dir{"handoff-file"};
    ScopedTempDir temp;
    const auto    source = temp.path / "plate.gcode.3mf";
    write_file(source, "original-3mf");

    std::string copy_path;
    std::string copy_dir;
    {
        GUI::PrinterAgentHandoffFile file(source.string());
        copy_path = file.path();
        copy_dir  = boost::filesystem::path(copy_path).parent_path().string();
        CHECK(copy_path != source.string());
        CHECK(copy_path.rfind(Slic3r::data_dir(), 0) == 0);
        CHECK(read_file(copy_path) == "original-3mf");
#ifndef _WIN32
        const auto permissions = boost::filesystem::status(boost::filesystem::path(copy_dir)).permissions();
        CHECK((permissions & boost::filesystem::others_all) == boost::filesystem::no_perms);
#endif

        // A later export replaces the source, not the copy the agent reads.
        write_file(source, "replaced");
        CHECK(read_file(copy_path) == "original-3mf");
    }
    CHECK_FALSE(boost::filesystem::exists(copy_path));
    CHECK_FALSE(boost::filesystem::exists(copy_dir));
}

TEST_CASE("A handoff file reports a source it cannot copy", "[PluginPrinterAgent]")
{
    ScopedDataDir data_dir{"handoff-file-missing"};
    ScopedTempDir temp;
    CHECK_THROWS(GUI::PrinterAgentHandoffFile((temp.path / "missing.gcode.3mf").string()));
}

TEST_CASE("A pre-created handoff snapshot survives cancel grace and job destruction", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    REQUIRE_FALSE(Slic3r::data_dir().empty());
    ScopedTempDir markers{boost::filesystem::path(Slic3r::data_dir())};
    ScopedTempDir temp;
    const auto    original    = temp.path / "plate.gcode.3mf";
    const auto    entered     = markers.path / "entered";
    const auto    entered_tmp = markers.path / "entered.tmp";
    const auto    release     = markers.path / "release";
    write_file(original, "original-3mf");

    const std::string entered_tmp_literal = py::repr(py::str(entered_tmp.string())).cast<std::string>();
    const std::string entered_literal     = py::repr(py::str(entered.string())).cast<std::string>();
    const std::string release_literal     = py::repr(py::str(release.string())).cast<std::string>();
    auto agent = make_agent("    def start_local_print(self, params, update_fn, cancel_fn):\n"
                            "        import os, time\n"
                            "        with open(" + entered_tmp_literal + ", 'w') as f:\n"
                            "            f.write('entered')\n"
                            "        os.replace(" + entered_tmp_literal + ", " + entered_literal + ")\n"
                            "        while not os.path.exists(" + release_literal + "):\n"
                            "            time.sleep(0.01)\n"
                            "        return 0\n");
    REQUIRE(agent.agent);

    const auto call_running = std::make_shared<std::atomic<bool>>(true);
    HandoffCtl ctl;
    std::string snapshot_path;
    std::string snapshot_dir;
    bool        agent_entered = false;
    {
        auto handoff_file = std::make_shared<GUI::PrinterAgentHandoffFile>(original.string());
        snapshot_path     = handoff_file->path();
        snapshot_dir      = boost::filesystem::path(snapshot_path).parent_path().string();

        PrintParams params{};
        params.filename = snapshot_path;
        GUI::PrinterAgentHandoffJob job(GUI::PrinterAgentHandoffJob::Action::print, params, agent.agent, call_running,
                                        TEST_CANCEL_GRACE, "project", handoff_file);

        std::thread worker([&] { job.process(ctl); });
        {
            py::gil_scoped_release nogil;
            for (int i = 0; i < 500 && !boost::filesystem::exists(entered); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            agent_entered = boost::filesystem::exists(entered);
            ctl.canceled  = true;
            // process() returns after the cancel grace expires; the agent is still blocked.
            worker.join();
        }
    }

    const bool        snapshot_was_present = boost::filesystem::exists(snapshot_path);
    const std::string snapshot_content     = snapshot_was_present ? read_file(snapshot_path) : std::string();
    const bool        agent_still_running  = call_running->load();

    {
        py::gil_scoped_release nogil;
        write_file(release, "");
        for (int i = 0; i < 500 && (call_running->load() || boost::filesystem::exists(snapshot_dir)); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    CHECK(agent_entered);
    CHECK(agent_still_running);
    CHECK(snapshot_was_present);
    CHECK(snapshot_content == "original-3mf");
    CHECK_FALSE(call_running->load());
    CHECK_FALSE(boost::filesystem::exists(snapshot_dir));
}

TEST_CASE("A handoff submission signal reports paired lifecycle events", "[PluginPrinterAgent][LifecycleEvents]")
{
    std::vector<LifecycleEvent>        events;
    std::vector<LifecycleEventContext> contexts;
    ScopedLifecycleHook                hook([&](LifecycleEvent event, const LifecycleEventContext &ctx) {
        events.push_back(event);
        contexts.push_back(ctx);
    });

    std::vector<std::function<void()>> pending;
    auto lifecycle = std::make_shared<GUI::PrinterAgentHandoffJob::Lifecycle>(
        GUI::PrinterAgentHandoffJob::Action::print, "project",
        [&](std::function<void()> fn) { pending.push_back(std::move(fn)); });

    CHECK_FALSE(lifecycle->handle_update(PrintingStageSending, 0, "ordinary progress"));
    CHECK_FALSE(lifecycle->handle_update(PRINTER_AGENT_HANDOFF_SUBMIT_STATUS, 0, "Uploading"));
    CHECK_FALSE(lifecycle->handle_update(PRINTER_AGENT_HANDOFF_SUBMIT_STATUS, 0, "printer-1"));
    CHECK_FALSE(lifecycle->handle_update(PRINTER_AGENT_HANDOFF_SUBMIT_STATUS, 1, handoff_signal("printer-1")));
    CHECK_FALSE(lifecycle->handle_update(PRINTER_AGENT_HANDOFF_SUBMIT_STATUS, 0, handoff_signal("   ")));
    CHECK_FALSE(lifecycle->handle_update(PRINTER_AGENT_HANDOFF_SUBMIT_STATUS, 0, handoff_signal(std::string("printer\n1"))));
    CHECK(lifecycle->handle_update(PRINTER_AGENT_HANDOFF_SUBMIT_STATUS, 0, handoff_signal(" printer-1 ")));
    CHECK_FALSE(lifecycle->handle_update(PRINTER_AGENT_HANDOFF_SUBMIT_STATUS, 0, handoff_signal("printer-2")));

    // Started is synchronous on the agent thread, before update_fn returns.
    REQUIRE(events.size() == 1);
    REQUIRE(contexts.size() == 1);
    CHECK(events[0] == LifecycleEvent::PrintJobStarted);
    CHECK(contexts[0].device_id == " printer-1 "); // Opaque id is preserved exactly.
    CHECK(contexts[0].source == "print_job");
    CHECK(pending.empty()); // Finished is the only UI-dispatched event.

    lifecycle->finish(0, false);
    REQUIRE(pending.size() == 1);
    CHECK(events.size() == 1); // Finish waits for the UI dispatch.
    pending[0]();
    REQUIRE(events.size() == 2);
    CHECK(events[1] == LifecycleEvent::PrintJobFinished);
    REQUIRE(contexts.size() == 2);
    CHECK(contexts[1].name == "project");
    CHECK(contexts[1].device_id == " printer-1 ");
    CHECK(contexts[1].source == "print_job");
    CHECK(contexts[1].code == LifecycleEvtCode::Ok);
    CHECK(contexts[1].msg.empty());
    CHECK_FALSE(lifecycle->handle_update(PRINTER_AGENT_HANDOFF_SUBMIT_STATUS, 0, handoff_signal("printer-3")));
}

TEST_CASE("A handoff finish waits for a reentrant started broadcast", "[PluginPrinterAgent][LifecycleEvents]")
{
    std::vector<LifecycleEvent> events;
    std::vector<std::function<void()>> pending;
    bool deferred_inside_start = false;
    std::shared_ptr<GUI::PrinterAgentHandoffJob::Lifecycle> lifecycle;
    ScopedLifecycleHook hook([&](LifecycleEvent event, const LifecycleEventContext &) {
        events.push_back(event);
        if (event == LifecycleEvent::PrintJobStarted) {
            lifecycle->finish(0, false); // Reenters finish while Started is still broadcasting.
            deferred_inside_start = pending.empty();
        }
    });

    lifecycle = std::make_shared<GUI::PrinterAgentHandoffJob::Lifecycle>(
        GUI::PrinterAgentHandoffJob::Action::print, "project",
        [&](std::function<void()> fn) { pending.push_back(std::move(fn)); });

    REQUIRE(lifecycle->handle_update(PRINTER_AGENT_HANDOFF_SUBMIT_STATUS, 0, handoff_signal("printer-1")));
    REQUIRE(events.size() == 1);
    CHECK(events[0] == LifecycleEvent::PrintJobStarted);
    CHECK(deferred_inside_start); // No finish callback ran while Started was still unwinding.
    // The reentrant finish is deferred until the started broadcast has completed, then queued.
    REQUIRE(pending.size() == 1);
    pending[0]();
    REQUIRE(events.size() == 2);
    CHECK(events[1] == LifecycleEvent::PrintJobFinished);
}

TEST_CASE("A handoff without a submission signal reports no lifecycle events", "[PluginPrinterAgent][LifecycleEvents]")
{
    std::vector<LifecycleEvent> events;
    ScopedLifecycleHook         hook([&](LifecycleEvent event, const LifecycleEventContext &) { events.push_back(event); });

    std::vector<std::function<void()>> pending;
    auto lifecycle = std::make_shared<GUI::PrinterAgentHandoffJob::Lifecycle>(
        GUI::PrinterAgentHandoffJob::Action::print, "project",
        [&](std::function<void()> fn) { pending.push_back(std::move(fn)); });

    CHECK_FALSE(lifecycle->handle_update(PrintingStageSending, 0, "ordinary progress"));
    lifecycle->finish(0, false);
    CHECK(pending.empty());
    CHECK_FALSE(lifecycle->handle_update(PRINTER_AGENT_HANDOFF_SUBMIT_STATUS, 0, handoff_signal("printer-1")));
    CHECK(pending.empty());
    CHECK(events.empty());
}

TEST_CASE("A signaled handoff reports cancellation from the actual return", "[PluginPrinterAgent][LifecycleEvents]")
{
    std::vector<LifecycleEvent>        events;
    std::vector<LifecycleEventContext> contexts;
    ScopedLifecycleHook                hook([&](LifecycleEvent event, const LifecycleEventContext &ctx) {
        events.push_back(event);
        contexts.push_back(ctx);
    });

    std::vector<std::function<void()>> pending;
    auto lifecycle = std::make_shared<GUI::PrinterAgentHandoffJob::Lifecycle>(
        GUI::PrinterAgentHandoffJob::Action::print, "project",
        [&](std::function<void()> fn) { pending.push_back(std::move(fn)); });

    REQUIRE(lifecycle->handle_update(PRINTER_AGENT_HANDOFF_SUBMIT_STATUS, 0, handoff_signal("printer-1")));
    REQUIRE(events.size() == 1);
    lifecycle->finish(BAMBU_NETWORK_ERR_CANCELED, false);
    REQUIRE(pending.size() == 1);
    pending[0]();
    REQUIRE(events.size() == 2);
    REQUIRE(contexts.size() == 2);
    CHECK(events[0] == LifecycleEvent::PrintJobStarted);
    CHECK(events[1] == LifecycleEvent::PrintJobFinished);
    CHECK(contexts[1].device_id == "printer-1");
    CHECK(contexts[1].code == LifecycleEvtCode::Warn);
    CHECK(contexts[1].msg == "cancelled");
}

TEST_CASE("A signaled handoff reports failure and send events", "[PluginPrinterAgent][LifecycleEvents]")
{
    std::vector<LifecycleEvent>        events;
    std::vector<LifecycleEventContext> contexts;
    ScopedLifecycleHook                hook([&](LifecycleEvent event, const LifecycleEventContext &ctx) {
        events.push_back(event);
        contexts.push_back(ctx);
    });

    auto run = [&](GUI::PrinterAgentHandoffJob::Action action, int result, bool exception) {
        events.clear();
        contexts.clear();
        std::vector<std::function<void()>> pending;
        auto lifecycle = std::make_shared<GUI::PrinterAgentHandoffJob::Lifecycle>(
            action, "project", [&](std::function<void()> fn) { pending.push_back(std::move(fn)); });
        REQUIRE(lifecycle->handle_update(PRINTER_AGENT_HANDOFF_SUBMIT_STATUS, 0, handoff_signal("printer-1")));
        REQUIRE(events.size() == 1);
        lifecycle->finish(result, exception);
        REQUIRE(pending.size() == 1);
        pending[0]();
        REQUIRE(events.size() == 2);
        REQUIRE(contexts.size() == 2);
    };

    run(GUI::PrinterAgentHandoffJob::Action::print, -5, false);
    CHECK(events[0] == LifecycleEvent::PrintJobStarted);
    CHECK(events[1] == LifecycleEvent::PrintJobFinished);
    CHECK(contexts[1].code == LifecycleEvtCode::Error);
    CHECK(contexts[1].msg == "failed");

    run(GUI::PrinterAgentHandoffJob::Action::print, -1, true);
    CHECK(contexts[1].code == LifecycleEvtCode::Error);
    CHECK(contexts[1].msg == "exception");

    run(GUI::PrinterAgentHandoffJob::Action::send, 0, false);
    CHECK(events[0] == LifecycleEvent::SendJobStarted);
    CHECK(events[1] == LifecycleEvent::SendJobFinished);
    CHECK(contexts[0].source == "send_job");
    CHECK(contexts[1].code == LifecycleEvtCode::Ok);
}

TEST_CASE("The printer agent module exposes the handoff submission status", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    (void) PythonPluginBridge::instance();
    py::object printer_agent = py::module_::import("orca").attr("printer_agent");
    CHECK(printer_agent.attr("HANDOFF_SUBMIT_STATUS").cast<int>() == PRINTER_AGENT_HANDOFF_SUBMIT_STATUS);
    CHECK(printer_agent.attr("HANDOFF_SUBMIT_PREFIX").cast<std::string>() == PRINTER_AGENT_HANDOFF_SUBMIT_PREFIX);
}

TEST_CASE("A Python takeover signals through the handoff job for print and send", "[PluginPrinterAgent][Python][LifecycleEvents]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto recorder = std::make_shared<HandoffLifecycleRecorder>();
    ScopedLifecycleHook hook([recorder](LifecycleEvent event, const LifecycleEventContext &ctx) {
        recorder->record(event, ctx);
    });

    ScopedTempDir temp;
    const auto    params = handoff_params(temp);

    SECTION("print") {
        auto agent = make_agent("    def start_local_print(self, params, update_fn, cancel_fn):\n"
                                "        update_fn(orca.printer_agent.HANDOFF_SUBMIT_STATUS, 0, orca.printer_agent.HANDOFF_SUBMIT_PREFIX + 'printer-1')\n"
                                "        return 0\n");
        REQUIRE(agent.agent);

        const auto call_running = std::make_shared<std::atomic<bool>>(true);
        HandoffCtl ctl;
        GUI::PrinterAgentHandoffJob job(GUI::PrinterAgentHandoffJob::Action::print, params, agent.agent, call_running,
                                        TEST_CANCEL_GRACE, "project", {}, [recorder](std::function<void()> fn) {
                                            recorder->queue(std::move(fn));
                                        });
        {
            py::gil_scoped_release nogil;
            job.process(ctl);
        }
        CHECK(job.result() == 0);
        const auto pending = recorder->take_pending();
        REQUIRE(recorder->events_snapshot().size() == 1); // Started fired synchronously inside update_fn.
        REQUIRE(pending.size() == 1);                     // Finished waited for the UI dispatch.
        pending[0]();
        const auto events   = recorder->events_snapshot();
        const auto contexts = recorder->contexts_snapshot();
        REQUIRE(events.size() == 2);
        CHECK(events[0] == LifecycleEvent::PrintJobStarted);
        CHECK(events[1] == LifecycleEvent::PrintJobFinished);
        REQUIRE(contexts.size() == 2);
        CHECK(contexts[0].device_id == "printer-1");
        CHECK(contexts[1].device_id == "printer-1");
        CHECK(contexts[1].code == LifecycleEvtCode::Ok);
    }

    SECTION("send") {
        auto agent = make_agent("    def start_send_gcode_to_sdcard(self, params, update_fn, cancel_fn, wait_fn):\n"
                                "        update_fn(orca.printer_agent.HANDOFF_SUBMIT_STATUS, 0, orca.printer_agent.HANDOFF_SUBMIT_PREFIX + 'printer-2')\n"
                                "        return 0\n");
        REQUIRE(agent.agent);

        const auto call_running = std::make_shared<std::atomic<bool>>(true);
        HandoffCtl ctl;
        GUI::PrinterAgentHandoffJob job(GUI::PrinterAgentHandoffJob::Action::send, params, agent.agent, call_running,
                                        TEST_CANCEL_GRACE, "project", {}, [recorder](std::function<void()> fn) {
                                            recorder->queue(std::move(fn));
                                        });
        {
            py::gil_scoped_release nogil;
            job.process(ctl);
        }
        CHECK(job.result() == 0);
        const auto pending = recorder->take_pending();
        REQUIRE(recorder->events_snapshot().size() == 1);
        REQUIRE(pending.size() == 1);
        pending[0]();
        const auto events   = recorder->events_snapshot();
        const auto contexts = recorder->contexts_snapshot();
        REQUIRE(events.size() == 2);
        CHECK(events[0] == LifecycleEvent::SendJobStarted);
        CHECK(events[1] == LifecycleEvent::SendJobFinished);
        REQUIRE(contexts.size() == 2);
        CHECK(contexts[0].device_id == "printer-2");
        CHECK(contexts[1].device_id == "printer-2");
        CHECK(contexts[0].source == "send_job");
        CHECK(contexts[1].code == LifecycleEvtCode::Ok);
    }
}

TEST_CASE("A Python takeover without a signal and a signal after cancel grace", "[PluginPrinterAgent][Python][LifecycleEvents]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto recorder = std::make_shared<HandoffLifecycleRecorder>();
    ScopedLifecycleHook hook([recorder](LifecycleEvent event, const LifecycleEventContext &ctx) {
        recorder->record(event, ctx);
    });

    ScopedTempDir temp;
    const auto    params = handoff_params(temp);

    SECTION("no signal") {
        auto agent = make_agent("    def start_local_print(self, params, update_fn, cancel_fn): return 0\n");
        REQUIRE(agent.agent);

        const auto call_running = std::make_shared<std::atomic<bool>>(true);
        HandoffCtl ctl;
        GUI::PrinterAgentHandoffJob job(GUI::PrinterAgentHandoffJob::Action::print, params, agent.agent, call_running,
                                        TEST_CANCEL_GRACE, "project", {}, [recorder](std::function<void()> fn) {
                                            recorder->queue(std::move(fn));
                                        });
        {
            py::gil_scoped_release nogil;
            job.process(ctl);
        }
        CHECK(job.result() == 0);
        CHECK(recorder->events_snapshot().empty());
        CHECK(recorder->take_pending().empty());
    }

    SECTION("signal after cancel grace") {
        ScopedTempDir markers{boost::filesystem::path(Slic3r::data_dir())};
        const auto    entered     = markers.path / "entered";
        const auto    entered_tmp = markers.path / "entered.tmp";
        const auto    release     = markers.path / "release";

        const std::string entered_tmp_literal = py::repr(py::str(entered_tmp.string())).cast<std::string>();
        const std::string entered_literal     = py::repr(py::str(entered.string())).cast<std::string>();
        const std::string release_literal     = py::repr(py::str(release.string())).cast<std::string>();
        auto agent = make_agent("    def start_local_print(self, params, update_fn, cancel_fn):\n"
                                "        import os, time\n"
                                "        with open(" + entered_tmp_literal + ", 'w') as f:\n"
                                "            f.write('entered')\n"
                                "        os.replace(" + entered_tmp_literal + ", " + entered_literal + ")\n"
                                "        while not os.path.exists(" + release_literal + "):\n"
                                "            time.sleep(0.01)\n"
                                "        update_fn(orca.printer_agent.HANDOFF_SUBMIT_STATUS, 0, orca.printer_agent.HANDOFF_SUBMIT_PREFIX + 'printer-late')\n"
                                "        return 0\n");
        REQUIRE(agent.agent);

        const auto call_running = std::make_shared<std::atomic<bool>>(true);
        HandoffCtl ctl;
        ctl.canceled = true;
        GUI::PrinterAgentHandoffJob job(GUI::PrinterAgentHandoffJob::Action::print, params, agent.agent, call_running,
                                        TEST_CANCEL_GRACE, "project", {}, [recorder](std::function<void()> fn) {
                                            recorder->queue(std::move(fn));
                                        });

        std::atomic<bool> process_done{false};
        std::thread       processor([&] {
            try {
                job.process(ctl);
            } catch (...) {
                BOOST_LOG_TRIVIAL(error) << "handoff late-grace test: process() threw";
            }
            process_done.store(true, std::memory_order_release);
        });
        bool process_returned_before_release = false;
        // Release the agent and join the processor on every path, including an assertion failure or
        // a regressed grace timeout that leaves process() blocked. The waiting is bounded so the
        // test cannot hang on a broken grace deadline.
        ScopeGuard cleanup([&] {
            try {
                write_file(release, "");
            } catch (...) {
            }
            if (processor.joinable())
                processor.join();
        });
        {
            py::gil_scoped_release nogil;
            for (int i = 0; i < 500 && !boost::filesystem::exists(entered); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            for (int i = 0; i < 500 && !process_done.load(std::memory_order_acquire); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            process_returned_before_release = process_done.load(std::memory_order_acquire);
            write_file(release, "");
            for (int i = 0; i < 500 && call_running->load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (processor.joinable())
                processor.join();
        }
        CHECK(process_returned_before_release);
        CHECK(job.result() == BAMBU_NETWORK_ERR_CANCELED);
        CHECK(boost::filesystem::exists(entered));
        const auto pending = recorder->take_pending();
        REQUIRE(recorder->events_snapshot().size() == 1); // The late signal was accepted; Started is synchronous.
        REQUIRE(pending.size() == 1);                     // Finished only after the actual return.
        pending[0]();
        const auto events   = recorder->events_snapshot();
        const auto contexts = recorder->contexts_snapshot();
        REQUIRE(events.size() == 2);
        CHECK(events[0] == LifecycleEvent::PrintJobStarted);
        CHECK(events[1] == LifecycleEvent::PrintJobFinished);
        REQUIRE(contexts.size() == 2);
        CHECK(contexts[1].device_id == "printer-late");
        CHECK(contexts[1].code == LifecycleEvtCode::Ok);
    }
}

TEST_CASE("A Python lifecycle observer sees a takeover signal synchronously", "[PluginPrinterAgent][Python][LifecycleEvents]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    const std::string key = "Signal_Plugin";
    write_plugin_source(key, R"PY(# /// script
# requires-python = ">=3.12"
# dependencies = []
#
# [tool.orcaslicer.plugin]
# name = "Signal Plugin"
# description = "Lifecycle observer fixture"
# author = "tests"
# version = "1.0"
# type = "printer-connection"
# ///
import orca

ORDER = []

class SignalAgent(orca.printer_agent.PrinterAgentBase):
    def get_name(self):
        return "Signal Agent"

    def get_agent_info(self):
        return orca.printer_agent.AgentInfo(
            id="signal-agent", name="Signal Agent", version="1.0", description="")

    def start_local_print(self, params, update_fn, cancel_fn):
        ORDER.append("before")
        update_fn(orca.printer_agent.HANDOFF_SUBMIT_STATUS, 0,
                  orca.printer_agent.HANDOFF_SUBMIT_PREFIX + "printer-1")
        ORDER.append("after")
        return 0

    def on_lifecycle_event(self, event, ctx):
        if event == orca.LifecycleEvent.PrintJobStarted:
            ORDER.append("PrintJobStarted")
        elif event == orca.LifecycleEvent.PrintJobFinished:
            ORDER.append("PrintJobFinished")

@orca.plugin
class SignalPlugin(orca.base):
    def register_capabilities(self):
        orca.register_capability(SignalAgent)
)PY");

    PluginManager& manager = PluginManager::instance();
    manager.discover_plugins(/*async=*/false, /*clear=*/true);
    manager.load_plugin(key, /*skip_deps=*/true, {"Signal Agent"});
    std::string error;
    REQUIRE(manager.wait_for_plugin_load(key, std::chrono::seconds(30), error));
    INFO("load error: " << error);
    auto capability = manager.get_plugin_capability({PluginCapabilityType::PrinterConnection, "Signal Agent", key},
                                                    /*only_enabled=*/true);
    REQUIRE(capability);
    auto agent = std::dynamic_pointer_cast<IPrinterAgent>(capability);
    REQUIRE(agent);

    ScopedTempDir temp;
    auto          params = handoff_params(temp);
    auto          pending = std::make_shared<std::vector<std::function<void()>>>();
    const auto call_running = std::make_shared<std::atomic<bool>>(true);
    HandoffCtl ctl;
    GUI::PrinterAgentHandoffJob job(GUI::PrinterAgentHandoffJob::Action::print, params, agent, call_running,
                                    TEST_CANCEL_GRACE, "project", {}, [pending](std::function<void()> fn) {
                                        pending->push_back(std::move(fn));
                                    });
    job.process(ctl);
    CHECK(job.result() == 0);
    REQUIRE(pending->size() == 1);

    {
        py::gil_scoped_acquire gil;
        py::module_ plugin_module = py::module_::import(key.c_str());
        py::list    order = py::reinterpret_borrow<py::list>(plugin_module.attr("ORDER"));
        REQUIRE(py::len(order) == 3);
        CHECK(order[0].cast<std::string>() == "before");
        CHECK(order[1].cast<std::string>() == "PrintJobStarted");
        CHECK(order[2].cast<std::string>() == "after");

        (*pending)[0]();
        REQUIRE(py::len(order) == 4);
        CHECK(order[3].cast<std::string>() == "PrintJobFinished");
    }

    manager.unload_plugin(key);
}

TEST_CASE("A UI-thread takeover signal is rejected and a worker signal accepted", "[PluginPrinterAgent][Python][LifecycleEvents]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto recorder = std::make_shared<HandoffLifecycleRecorder>();
    ScopedLifecycleHook hook([recorder](LifecycleEvent event, const LifecycleEventContext &ctx) {
        recorder->record(event, ctx);
    });

    ScopedTempDir temp;
    const auto    params = handoff_params(temp);
    auto          agent = make_agent("    def start_local_print(self, params, update_fn, cancel_fn):\n"
                                     "        update_fn(orca.printer_agent.HANDOFF_SUBMIT_STATUS, 0, orca.printer_agent.HANDOFF_SUBMIT_PREFIX + 'printer-1')\n"
                                     "        return 0\n");
    REQUIRE(agent.agent);

    SECTION("UI thread rejected") {
        const auto call_running = std::make_shared<std::atomic<bool>>(true);
        HandoffCtl ctl;
        GUI::PrinterAgentHandoffJob job(GUI::PrinterAgentHandoffJob::Action::print, params, agent.agent, call_running,
                                        TEST_CANCEL_GRACE, "project", {},
                                        [recorder](std::function<void()> fn) { recorder->queue(std::move(fn)); },
                                        [] { return true; });
        {
            py::gil_scoped_release nogil;
            job.process(ctl);
        }
        CHECK(job.result() == 0);
        CHECK(recorder->events_snapshot().empty());
        CHECK(recorder->take_pending().empty());
    }

    SECTION("worker accepted") {
        const auto call_running = std::make_shared<std::atomic<bool>>(true);
        HandoffCtl ctl;
        GUI::PrinterAgentHandoffJob job(GUI::PrinterAgentHandoffJob::Action::print, params, agent.agent, call_running,
                                        TEST_CANCEL_GRACE, "project", {},
                                        [recorder](std::function<void()> fn) { recorder->queue(std::move(fn)); },
                                        [] { return false; });
        {
            py::gil_scoped_release nogil;
            job.process(ctl);
        }
        CHECK(job.result() == 0);
        REQUIRE(recorder->events_snapshot().size() == 1);
        const auto pending = recorder->take_pending();
        REQUIRE(pending.size() == 1);
        pending[0]();
        REQUIRE(recorder->events_snapshot().size() == 2);
    }
}
