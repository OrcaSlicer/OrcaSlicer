#pragma once
#include <chrono>
#include <map>
#include <mutex>
#include "libslic3r/CommonDefs.hpp"

#include <string>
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
    std::chrono::steady_clock::time_point m_lan_connect_started; /* the selected LAN machine's last connect */
    std::string m_connected_lan_machine;                        /* dev_id whose LAN MQTT session reported ConnectStatusOk */
    std::string m_lost_lan_machine;                             /* dev_id cleared on ConnectStatusLost, restorable on auto-reconnect */
    std::string m_sleep_suspended_machine;                      /* dev_id disconnected before system sleep, reconnected after wake */
    std::string selected_machine;                               /* dev_id */
    std::string local_selected_machine;                         /* dev_id */
    std::map<std::string, MachineObject*> localMachineList;     /* dev_id -> MachineObject*, localMachine SSDP   */
    std::map<std::string, MachineObject*> userMachineList;      /* dev_id -> MachineObject*  cloudMachine of User */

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
    bool is_refresher_running() const;

    MachineObject* get_selected_machine();
    bool set_selected_machine(std::string dev_id);
    // Clears the current LAN selection after ConnectStatusLost / ConnectStatusFailed without
    // wiping the persisted last_selected_machine. For the Bambu agent, avoids calling
    // disconnect_printer() once the MQTT session is already down (the 01.10 plugin skips
    // disconnect()->wait() when !is_connected() yet still frees its callback object while
    // Paho's automatic reconnect timer is active). Returns true if dev_id was selected.
    bool clear_lan_selection_on_disconnect(const std::string& dev_id, bool connection_lost);
    // Marks dev_id's LAN connection live on ConnectStatusOk and restores selection if it was
    // cleared by ConnectStatusLost and the user has not picked another printer. Returns true
    // if dev_id is selected after handling the event.
    bool restore_lan_selection_on_reconnect(const std::string& dev_id);
    // Cleanly disconnects an online LAN printer before system sleep while its socket is still
    // up, remembering it for resume_lan_after_sleep() without wiping last_selected_machine.
    // For the Bambu agent, skips disconnect_printer() unless the LAN session is confirmed up
    // and not mid-connect.
    void suspend_lan_for_sleep();
    // Reconnects the LAN printer saved by suspend_lan_for_sleep() if the user has not picked
    // another printer and the machine still belongs to the active agent.
    void resume_lan_after_sleep();

    // why: clears stale sidebar sync-status / AMS visuals. Public so the printer-agent
    // swap path can reuse it instead of duplicating the two sidebar calls.
    void OnSelectedMachineLost();

    void record_user_last_machine(const std::string& dev_id);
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
    void on_machine_alive(std::string json_str);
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

    void OnMachineBindStateChanged(MachineObject* obj, const std::string& new_state);
    void OnSelectedMachineChanged(const std::string& pre_dev_id, const std::string& new_dev_id);


    /*TODO*/
public:
    // to remove
    MachineObject* insert_local_device(const BBLocalMachine& machine,
        std::string connection_type, std::string bind_state, std::string version,
        std::string access_code);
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
    bool IsRunning() const { return m_timer != nullptr && m_timer->IsRunning(); }

protected:
    virtual void on_timer(wxTimerEvent& event);
};
};
