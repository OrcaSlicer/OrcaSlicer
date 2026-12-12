#include <catch2/catch_all.hpp>

#include "slic3r/Utils/bambu_networking.hpp"
#include <slic3r/plugin/PluginManager.hpp>
#include <slic3r/plugin/PythonInterpreter.hpp>
#include <slic3r/plugin/PythonPluginBridge.hpp>
#include <slic3r/plugin/PythonPluginInterface.hpp>
#include <slic3r/Utils/IPrinterAgent.hpp>
#include <slic3r/GUI/Jobs/Job.hpp>
#include <slic3r/GUI/Jobs/PrinterAgentHandoffJob.hpp>

#include <pybind11/embed.h>
#include <pybind11/pybind11.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <thread>

#include <catch2/catch_test_macros.hpp>
#include "plugin_test_utils.hpp"
#include <pybind11/pytypes.h>
#include <pybind11/eval.h>
#include <pybind11/gil.h>
#include <pybind11/cast.h>

namespace py = pybind11;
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

int run_print_handoff(const Agent&                              agent,
                      HandoffCtl&                               ctl,
                      const std::shared_ptr<std::atomic<bool>>& call_running = std::make_shared<std::atomic<bool>>(true))
{
    GUI::PrinterAgentHandoffJob job(GUI::PrinterAgentHandoffJob::Action::print, PrintParams{}, agent.agent, call_running,
                                    TEST_CANCEL_GRACE);
    py::gil_scoped_release nogil;
    job.process(ctl);
    return job.result();
}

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
