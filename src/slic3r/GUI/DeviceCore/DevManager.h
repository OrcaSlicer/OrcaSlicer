#pragma once
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include "libslic3r/CommonDefs.hpp"

#include <string>
#include <utility>
#include <vector>
#include <wx/object.h>
#include <wx/string.h>
#include <wx/timer.h>

namespace Slic3r
{
//Previous definitions
struct BBLocalMachine;
class MachineObject;
class NetworkAgent;
class AppConfig;

namespace GUI {
class GUI_App;
};

class DeviceManagerRefresher;
class DeviceManager
{
    friend class GUI::GUI_App;
    friend class DeviceManagerRefresher;
private:
    NetworkAgent* m_agent{ nullptr };
    AppConfig* m_app_config{ nullptr };
    DeviceManagerRefresher* m_refresher{ nullptr };

    bool m_enable_mutil_machine = false;

    std::mutex listMutex;
    bool m_restore_last_machine{ false };                       /* see restore_last_machine() */
    std::string m_restoring_printer;                            /* see is_restoring_printer() */
    std::chrono::steady_clock::time_point m_restore_started;     /* when m_restoring_printer was reconnected */
    std::chrono::steady_clock::time_point m_lan_connect_started; /* the selected LAN machine's last connect */
    std::string selected_machine;                               /* dev_id */
    std::string local_selected_machine;                         /* dev_id */
    std::map<std::string, MachineObject*> localMachineList;     /* dev_id -> MachineObject*, localMachine SSDP   */
    std::map<std::string, MachineObject*> userMachineList;      /* dev_id -> MachineObject*  cloudMachine of User */
    std::set<std::pair<std::string, std::string>> m_refused_discoveries; /* (dev_id, finder) already logged */
    std::function<std::string()> m_preset_printer_agent_fn;     /* see set_preset_printer_agent_fn() */
    std::string m_unconfirmed_owner;                            /* dev_id given an owner at selection, until it connects */

public:
    DeviceManager(NetworkAgent* agent = nullptr, bool enable_refresher = true,
                  AppConfig* app_config = nullptr);
    ~DeviceManager();

public:
    NetworkAgent* get_agent() const { return m_agent; }
    AppConfig* get_app_config() const;
    void set_agent(NetworkAgent* agent);

    void start_refresher();
    void stop_refresher();

    MachineObject* get_selected_machine();
    // record_connection false leaves last_connected_printers alone, for a deselect that is not the user's.
    bool set_selected_machine(std::string dev_id, bool record_connection = true);
    // The deselect before a printer agent swap. The swap tears the connection down; it is not the user
    // leaving the printer, so the printer stays remembered under the outgoing agent and as last connected.
    void deselect_for_agent_swap();
    // Drops the printer's LAN connection or cloud selection through the live agent; the selection stays.
    void disconnect_machine(const MachineObject& obj);
    // True when the Device page offers printers of every printer agent (use_printer_agents).
    bool cross_agent_selection() const;
    // The printers the Device page may select: with cross-agent selection, every registered agent's and the
    // ones that name no agent (see printer_owner_agent_id()); else the live agent's only.
    std::map<std::string, MachineObject*> get_selectable_machine_list();
    // The agent whose printers the printer picker lists first: the printer preset's with cross-agent
    // selection, else the live agent.
    std::string default_printer_agent_id() const;
    // The agent a printer belongs to: its own, or, with cross-agent selection, the preset's for a printer
    // saved without one, as printers saved before they were split by agent are. Else empty.
    std::string printer_owner_agent_id(const MachineObject& obj) const;
    // Whether a dialog may select the printer as its default pick: not one whose agent is only assumed,
    // which only the user's own choice selects.
    bool can_auto_select(const MachineObject& obj) const;
    // The printer preset's agent, which the app supplies.
    void set_preset_printer_agent_fn(std::function<std::string()> fn) { m_preset_printer_agent_fn = std::move(fn); }
    // The LAN connect result for dev_id. A printer given an owner at selection keeps it and is saved under
    // it once connected, and goes back to none when the connect fails.
    void on_printer_connect_result(const std::string& dev_id, bool connected);
    // The printer Prepare prints and syncs to.
    MachineObject* get_print_target();
    // The printers with a live connection; one at a time for now.
    std::vector<MachineObject*> get_connected_machines();

    // why: clears stale sidebar sync-status / AMS visuals. Public so the printer-agent
    // swap path can reuse it instead of duplicating the two sidebar calls.
    void OnSelectedMachineLost();

    void record_user_last_machine(const std::string& dev_id);
    // The dev ids of the printers connected when the app last ran, most recent first.
    std::vector<std::string> last_connected_printers() const;
    // Forgets last_connected_printers when use_printer_agents goes off: nothing records it while the setting
    // is off, so turning it back on must not reconnect a printer from before.
    void on_printer_agents_setting_changed();
    // With cross-agent selection and nothing selected, reconnects the last connected printer when it
    // is in the local list and belongs to an agent other than the preset's, so the preset's agent does
    // not decide which printer comes back. True when it did.
    bool restore_last_connected_printer(const std::string& preset_agent_id);
    // True while dev_id is the printer that restore brought back and its connect has not reported. Any
    // later selection, a reselect of the same printer included, ends it, so a later failure never falls
    // back over a printer picked by hand.
    bool is_restoring_printer(const std::string& dev_id) const { return !dev_id.empty() && dev_id == m_restoring_printer; }
    void clear_restoring_printer() { m_restoring_printer.clear(); }
    // How long the printer startup reconnected may take to connect before the preset's selection runs
    // instead. An agent that retries an unreachable printer, as the Orca agent does, reports no failure.
    static constexpr std::chrono::seconds RESTORE_WAIT{30};
    // True when the printer startup reconnected has not connected within RESTORE_WAIT of `now`.
    bool restore_timed_out(std::chrono::steady_clock::time_point now) const
    {
        return !m_restoring_printer.empty() && now - m_restore_started >= RESTORE_WAIT;
    }
    std::string get_user_last_machine() const;

    // local machine
    void           set_local_selected_machine(std::string dev_id) { local_selected_machine = dev_id; };
    MachineObject* get_local_selected_machine() const { return get_local_machine(local_selected_machine); }

    // local machine list
    void erase_local_machine(std::string dev_id) { localMachineList.erase(dev_id); }
    std::map<std::string, MachineObject*> get_local_machinelist() const { return localMachineList; }
    MachineObject* get_local_machine(std::string dev_id) const
    {
        auto it = localMachineList.find(dev_id);
        return (it != localMachineList.end()) ? it->second : nullptr;
    }

    // user machine
    std::map<std::string, MachineObject*> get_user_machinelist() const { return userMachineList; }
    std::string get_first_online_user_machine() const;
    void erase_user_machine(std::string dev_id) { userMachineList.erase(dev_id); }
    void clean_user_info(bool keep_local_selection = false);

    // Retain agent-owned LAN discoveries across a switch; the active-agent list filter keeps
    // entries from other agents hidden while allowing them to reappear when switched back.
    void clear_other_devices();

    void load_last_machine();
    // Selects the printer last selected under the live agent: now when it is one of the agent's
    // machines, else once an accepted cloud machine list holds it. Any selection, and logging out,
    // settle a pending restore.
    void restore_last_machine();
    bool has_pending_last_machine_restore() const { return m_restore_last_machine; }
    void update_user_machine_list_info(const std::string& provider);
    void parse_user_print_info(std::string body);
    void reload_printer_settings();

    MachineObject* get_user_machine(std::string dev_id, const std::string& provider);

    // subscribe
    void add_user_subscribe();
    void del_user_subscribe();
    void subscribe_device_list(std::vector<std::string> dev_list);
    // Selects the agent's selected machine again, which subscribes a cloud printer once the cloud
    // server has connected. A LAN printer is left as it is.
    void reselect_cloud_machine();

    /* my machine*/
    MachineObject* get_my_machine(std::string dev_id);
    std::map<std::string, MachineObject*> get_my_machine_list(const std::string& agent_id = "");
    std::map<std::string, MachineObject*> get_my_cloud_machine_list(const std::string& agent_id = "");
    void modify_device_name(std::string dev_id, std::string dev_name, const std::string& provider);

    // id of the currently live IPrinterAgent (IPrinterAgent::get_agent_info().id), or empty if
    // m_agent has no printer agent set yet. Pass to get_my_machine_list()/get_my_cloud_machine_list()
    // to scope results to the active agent.
    std::string get_current_printer_agent_id() const;

    /* create machine or update machine properties */
    // A discovery event from printer agent `agent_id`; the device is recorded under that agent.
    void on_machine_alive(std::string json_str, const std::string& agent_id);
    int query_bind_status(std::string& msg, const std::string& provider);

    // mutil-device
    void EnableMultiMachine(bool enable = true);
    bool IsMultiMachineEnabled() const { return m_enable_mutil_machine; }
    std::vector<std::string> subscribe_list_cache;//multiple machine subscribe list cache
    std::map<std::string, std::vector<std::string>> device_subseries;

private:
    // Load the LAN printers persisted in AppConfig into localMachineList. Runs from the
    // constructor when an agent is available and, for the case where the DeviceManager was
    // first built without one (network plugin not yet installed at startup), from set_agent()
    // once a real agent finally arrives - so paired printers survive a plugin install/hot
    // reload without an app restart.
    void load_local_machines_from_config();

    // Applies a cloud machine list under listMutex; false when the response is stale, holds no
    // device list or can't be parsed.
    bool read_user_print_info(const std::string& body);

    void keep_alive();
    void check_pushing();
    std::string get_current_cloud_provider() const;

    // With cross-agent selection, remembers the connected printer for the next start; empty forgets it.
    void record_last_connected_printer(const std::string& dev_id);

    void OnMachineBindStateChanged(MachineObject* obj, const std::string& new_state);
    void OnSelectedMachineChanged(const std::string& pre_dev_id, const std::string& new_dev_id);


    /*TODO*/
public:
    // to remove
    // model_advertised is true only when machine.printer_type came from the printer, not a preset or manual entry.
    MachineObject* insert_local_device(const BBLocalMachine& machine,
        std::string connection_type, std::string bind_state, std::string version,
        std::string access_code, bool model_advertised = false, const std::string& agent_id = {});
    static void update_local_machine(const MachineObject& m);
    static void update_local_machine(const MachineObject& m, AppConfig* config);
    void migrate_local_machine_model(MachineObject& machine, const std::string& agent_id,
                                     const std::string& model_name, const std::string& model_id);
    // By dev_id, else agent_id's entry with this address, whose key then replaces dev_id
    MachineObject* find_local_machine_for_host(const std::string& agent_id, std::string& dev_id) const;
    // True for Orca agent entries and for other non-Bambu LAN entries keyed by their address
    static bool local_machine_needs_rebind(const MachineObject& machine, const std::string& agent_id);
};

class DeviceManagerRefresher : public wxObject
{
    wxTimer* m_timer{nullptr};
    int m_timer_interval_msec = 5000;

    DeviceManager* m_manager{nullptr};

public:
    DeviceManagerRefresher(DeviceManager* manger);
    ~DeviceManagerRefresher();

public:
    void Start() { m_timer->Start(m_timer_interval_msec); }
    void Stop() { m_timer->Stop(); }

protected:
    virtual void on_timer(wxTimerEvent& event);
};
};
