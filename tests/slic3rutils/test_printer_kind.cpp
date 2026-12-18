#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <string>
#include <utility>

#include <libslic3r/AppConfig.hpp>
#include <slic3r/GUI/DeviceCore/DevManager.h>
#include <slic3r/GUI/DeviceCore/DevSelectedPreset.h>
#include <slic3r/GUI/DeviceManager.hpp>
#include <slic3r/Utils/IPrinterAgent.hpp>
#include <slic3r/Utils/MoonrakerPrinterAgent.hpp>
#include <slic3r/Utils/NetworkAgent.hpp>
#include <slic3r/Utils/NetworkAgentFactory.hpp>

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

// A printer agent that reports `id`; an empty id is a plug-in agent that fails to answer.
class AgentWithId final : public MoonrakerPrinterAgent
{
public:
    explicit AgentWithId(std::string id) : MoonrakerPrinterAgent(""), m_id(std::move(id)) {}
    AgentInfo get_agent_info() override { return {m_id, "Test agent", "1.0", "test agent"}; }

private:
    std::string m_id;
};

class TestPreset final : public DevSelectedPreset
{
public:
    explicit TestPreset(bool bbl_vendor) : m_bbl_vendor(bbl_vendor) {}
    bool bbl_vendor() const override { return m_bbl_vendor; }
    int  extruder_count() const override { return 1; }

private:
    bool m_bbl_vendor;
};

enum class SelectedPreset { none, bambu, other_vendor };
enum class Live { none, bbl, orca, moonraker, failing_plugin };

const char* name(SelectedPreset preset) { return preset == SelectedPreset::none ? "none" : preset == SelectedPreset::bambu ? "Bambu" : "other vendor"; }
const char* name(Live live)
{
    switch (live) {
    case Live::bbl: return "bbl";
    case Live::orca: return "orca";
    case Live::moonraker: return "moonraker";
    case Live::failing_plugin: return "a plug-in that does not answer";
    default: return "none";
    }
}
std::string live_id(Live live)
{
    switch (live) {
    case Live::bbl: return BBL_PRINTER_AGENT_ID;
    case Live::orca: return ORCA_PRINTER_AGENT_ID;
    case Live::moonraker: return "moonraker";
    default: return "";
    }
}

// One state of the table: a LAN printer of a manager whose live agent is `live`, with the setting and
// the selected preset as given.
struct State
{
    bool        use_printer_agents;
    std::string printer_id;
    Live        live;
    SelectedPreset      preset;
};

struct Printer
{
    AppConfig                      config;
    std::shared_ptr<IPrinterAgent> agent;
    NetworkAgent                   network;
    DeviceManager                  manager;
    TestPreset                     bambu{true};
    TestPreset                     other{false};
    MachineObject*                 object = nullptr;

    explicit Printer(const State& state)
        : agent(state.live == Live::none ? nullptr : std::make_shared<AgentWithId>(live_id(state.live)))
        , network(nullptr, agent)
        , manager(&network, false, &config)
    {
        config.set_bool("use_printer_agents", state.use_printer_agents);
        BBLocalMachine machine;
        machine.dev_id   = "state-device";
        machine.dev_name = "State device";
        machine.dev_ip   = "192.0.2.61";
        object           = manager.insert_local_device(machine, "lan", "free", "", "access-code");
        REQUIRE(object != nullptr);
        object->printer_agent_id = state.printer_id;
        if (state.preset != SelectedPreset::none)
            set_dev_selected_preset(state.preset == SelectedPreset::bambu ? &bambu : &other);
    }
    ~Printer() { set_dev_selected_preset(nullptr); }
    Printer(const Printer&)            = delete;
    Printer& operator=(const Printer&) = delete;
};

// The rule for the two helpers, written out: the printer's own id, or the live agent's when it has none,
// says whether it is OPCP; an OPCP printer is not Bambu; otherwise the printer's id says whether it is
// Bambu when the setting is on and it has one, and the selected preset's vendor says so otherwise.
bool expected_opcp(const State& s) { return (s.printer_id.empty() ? live_id(s.live) : s.printer_id) == ORCA_PRINTER_AGENT_ID; }
bool knows_own_agent(const State& s) { return s.use_printer_agents && !s.printer_id.empty(); }
bool expected_bbl(const State& s)
{
    if (expected_opcp(s))
        return false;
    return knows_own_agent(s) ? s.printer_id == BBL_PRINTER_AGENT_ID : s.preset == SelectedPreset::bambu;
}

} // namespace

TEST_CASE("Whether a printer is OPCP or Bambu follows one rule in every state", "[DeviceManager][printer_kind]")
{
    int rows = 0;
    for (const bool setting : {false, true})
        for (const char* id : {"", "bbl", "orca", "moonraker", "a-plugin"})
            for (const Live live : {Live::none, Live::bbl, Live::orca, Live::moonraker, Live::failing_plugin})
                for (const SelectedPreset preset : {SelectedPreset::none, SelectedPreset::bambu, SelectedPreset::other_vendor}) {
                    const State state{setting, id, live, preset};
                    Printer     printer(state);
                    INFO("setting " << (setting ? "on" : "off") << ", printer id '" << id << "', live agent " << name(live)
                                    << ", preset " << name(preset));
                    CHECK(printer.object->is_opcp() == expected_opcp(state));
                    CHECK(printer.object->is_bbl_agent_printer() == expected_bbl(state));
                    CHECK(is_bbl_agent_printer(printer.object) == expected_bbl(state));
                    ++rows;
                }
    CHECK(rows == 150);
}

TEST_CASE("Without a printer, the Bambu helper follows the selected preset", "[DeviceManager][printer_kind]")
{
    TestPreset bambu{true};
    TestPreset other{false};
    CHECK_FALSE(is_bbl_agent_printer(nullptr));
    set_dev_selected_preset(&bambu);
    CHECK(is_bbl_agent_printer(nullptr));
    set_dev_selected_preset(&other);
    CHECK_FALSE(is_bbl_agent_printer(nullptr));
    set_dev_selected_preset(nullptr);
}

TEST_CASE("A printer with no manager and the id orca is OPCP", "[DeviceManager][printer_kind]")
{
    // What tests/slic3rutils/test_ams_item.cpp relies on.
    MachineObject machine(nullptr, nullptr, "test", "test-device", "127.0.0.1");
    machine.printer_agent_id = ORCA_PRINTER_AGENT_ID;
    CHECK(machine.is_opcp());
    CHECK_FALSE(machine.is_bbl_agent_printer());

    TestPreset bambu{true};
    set_dev_selected_preset(&bambu);
    CHECK(machine.is_opcp());
    CHECK_FALSE(machine.is_bbl_agent_printer());

    machine.printer_agent_id = "moonraker";
    CHECK_FALSE(machine.is_opcp());
    CHECK(machine.is_bbl_agent_printer());
    set_dev_selected_preset(nullptr);
    CHECK_FALSE(machine.is_bbl_agent_printer());
}

TEST_CASE("A manager with no app and no settings of its own reads the setting as off", "[DeviceManager][printer_kind]")
{
    DeviceManager  manager(nullptr, false);
    BBLocalMachine machine;
    machine.dev_id   = "no-app-device";
    machine.dev_name = "No-app device";
    machine.dev_ip   = "192.0.2.62";
    MachineObject* object = manager.insert_local_device(machine, "lan", "free", "", "access-code");
    REQUIRE(object != nullptr);
    object->printer_agent_id = BBL_PRINTER_AGENT_ID;
    CHECK_FALSE(manager.cross_agent_selection());
    CHECK_FALSE(object->knows_own_agent());
    CHECK_FALSE(object->is_bbl_agent_printer());
}
