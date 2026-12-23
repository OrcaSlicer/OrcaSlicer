#include "DevManager.h"
#include "libslic3r/Utils.hpp"
#include <boost/algorithm/string/classification.hpp>
#include <boost/algorithm/string/constants.hpp>
#include <boost/algorithm/string/split.hpp>
#include <boost/log/trivial.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <mutex>
#include <chrono>
#include "libslic3r/LifecycleEvents.hpp"
#include <map>
#include <memory>
#include <cstdint>
#include <algorithm>
#include <cassert>
#include <nlohmann/json.hpp>

#include <exception>

#include <libslic3r/AppConfig.hpp>
#include <string>
#include "slic3r/GUI/DeviceCore/DevConfigUtil.h"
#include <utility>
#include <vector>
#include <set>
#include <wx/object.h>
#include <wx/app.h>
#include <wx/timer.h>
#include <wx/thread.h>
#include "CloudProvider.hpp"
#include "DevUtil.h"

// TODO: remove this include
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/Monitor.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/plugin/PluginManager.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"

#include "libslic3r/Time.hpp"

#include "IPrinterAgent.hpp"

using namespace nlohmann;

namespace {
    void refresh_printer_web_view()
    {
        if (!wxTheApp)
            return;
        auto refresh = [] {
            auto& app = Slic3r::GUI::wxGetApp();
            if (!app.is_closing() && app.app_config && app.app_config->get_bool("use_printer_agents"))
                if (auto* monitor = Slic3r::GUI::MonitorPanel::if_built())
                    monitor->update_web_tab();
        };
        if (wxIsMainThread())
            refresh();
        else
            Slic3r::GUI::wxGetApp().CallAfter(refresh);
    }

    // The printer last selected under each printer agent, keyed by agent id.
    const std::string LAST_SELECTED_MACHINE_SECTION = "last_selected_machine";
    // The dev ids of the printers connected when the app last ran, ';'-joined, whatever their agent.
    const std::string LAST_CONNECTED_PRINTERS_KEY = "last_connected_printers";
    // Builds before that kept one printer for every agent in this app key.
    const std::string LEGACY_LAST_SELECTED_MACHINE_KEY = "user_last_selected_machine";

    // Orca: access_code lives on BBLocalMachine::access_code (keyed by dev_id via
    // get_local_machines(), scoped by the record's own printer_agent_id field) - so binding a
    // printer under one agent doesn't silently appear as already-bound under a different,
    // independent agent. This only covers LAN devices (BBLocalMachine's own scope); access_code
    // and user_access_code used to be the only, flat dev_id-only AppConfig keys before
    // BBLocalMachine::access_code existed, and codes saved back then are still stored flat (no
    // agent association at all). Since BBL was the only agent that existed at the time, honor
    // those flat legacy keys as implicitly BBL's - but only for the BBL agent, so they aren't
    // leaked to other agents that never bound the device themselves.
    std::string get_access_code_with_legacy_fallback(Slic3r::AppConfig* config, const std::string& dev_id, const std::string& agent_id)
    {
        const auto& machines = config->get_local_machines();
        auto        it       = machines.find(dev_id);
        if (it != machines.end() && it->second.printer_agent_id == agent_id && !it->second.access_code.empty())
            return it->second.access_code;

        if (agent_id == Slic3r::BBL_PRINTER_AGENT_ID || agent_id.empty()) {
            std::string code = config->get("access_code", dev_id);
            if (code.empty())
                code = config->get("user_access_code", dev_id);
            return code;
        }
        return "";
    }

    // Scoped to the agent like the access code above; there is no legacy flat key to fall back to.
    std::string get_stored_ca_file(Slic3r::AppConfig* config, const std::string& dev_id, const std::string& agent_id)
    {
        const auto& machines = config->get_local_machines();
        auto        it       = machines.find(dev_id);
        return it != machines.end() && it->second.printer_agent_id == agent_id ? it->second.ca_file : "";
    }

    // A discovery sighting names the printer's LAN address without a scheme. Rewriting a typed
    // https://host:port to a bare host:port would drop the session back to ws://, so a sighting
    // of the same endpoint keeps the scheme the address was stored with.
    std::string keep_stored_tls_scheme(const std::string& stored, const std::string& reported)
    {
        if (reported.empty() || reported.find("://") != std::string::npos)
            return reported;
        const auto scheme_end = stored.find("://");
        if (scheme_end == std::string::npos || !boost::iequals(stored.substr(0, scheme_end), "https"))
            return reported;
        return stored.substr(scheme_end + 3) == reported ? stored : reported;
    }

}

namespace Slic3r
{
    namespace
    {
        // Seed the owning agent with the model already known from storage, cloud listing or
        // discovery so it can load the printer profile needed for private transport/feature
        // capability. This does not change the MachineObject's own provenance flag.
        void seed_agent_device_identity(NetworkAgent* agent, const std::string& expected_agent_id,
                                        const MachineObject& machine)
        {
            if (!agent || machine.get_dev_id().empty())
                return;
            const std::string& model = !machine.printer_type.empty() ? machine.printer_type : machine.reported_printer_model;
            if (!model.empty())
                agent->set_device_identity(expected_agent_id, machine.get_dev_id(), model);
        }
    }

    DeviceManager::DeviceManager(NetworkAgent* agent, bool enable_refresher, AppConfig* app_config)
    {
        m_agent      = agent;
        m_app_config = app_config;
        if (enable_refresher)
            m_refresher = new DeviceManagerRefresher(this);

        DevPrinterConfigUtil::InitFilePath(resources_dir());

        // Load saved local machines (needs an agent; when built without one the load is
        // deferred to set_agent()).
        if (agent) {
            load_local_machines_from_config();
        }
    }

    AppConfig* DeviceManager::get_app_config() const
    {
        return m_app_config ? m_app_config : GUI::wxGetApp().app_config;
    }

    void DeviceManager::load_local_machines_from_config()
    {
        AppConfig* config = get_app_config();
        if (!config)
            return;
        const auto local_machines = config->get_local_machines();
        for (auto& it : local_machines) {
            const auto& m = it.second;
            if (localMachineList.count(m.dev_id))
                continue;
            MachineObject* obj       = new MachineObject(this, m_agent, m.dev_name, m.dev_id, m.dev_ip);
            obj->printer_agent_id    = m.printer_agent_id;
            // A saved identity is not confirmed until this session sees the printer advertise it.
            obj->printer_type           = m.printer_type;
            obj->printer_model_advertised = false;
            obj->dev_connection_type = "lan";
            obj->bind_state          = "free";
            obj->bind_sec_link       = "secure";
            obj->m_is_online         = true;
            obj->last_alive          = Slic3r::Utils::get_current_time_utc();
            obj->set_access_code(get_access_code_with_legacy_fallback(config, m.dev_id, obj->printer_agent_id), false);
            obj->set_ca_file(m.ca_file, false);
            if (obj->has_access_right()) {
                seed_agent_device_identity(m_agent, obj->printer_agent_id, *obj);
                localMachineList.insert(std::make_pair(m.dev_id, obj));
            } else {
                config->erase_local_machine(m.dev_id);
                delete obj;
            }
        }
    }

    void DeviceManager::update_local_machine(const MachineObject& m, AppConfig* config)
    {
        if (config) {
            if (m.is_lan_mode_printer()) {
                if (m.has_access_right()) {
                    BBLocalMachine local_machine;
                    local_machine.dev_id           = m.get_dev_id();
                    local_machine.dev_name         = m.get_dev_name();
                    local_machine.dev_ip           = m.get_dev_ip();
                    local_machine.printer_type     = m.printer_type;
                    local_machine.printer_agent_id = m.printer_agent_id;
                    local_machine.access_code      = m.get_access_code();
                    local_machine.ca_file          = m.get_ca_file();
                    config->update_local_machine(local_machine);
                }
            } else {
                config->erase_local_machine(m.get_dev_id());
            }
        }
    }

    void DeviceManager::migrate_local_machine_model(MachineObject& machine, const std::string& agent_id,
                                                    const std::string& model_name, const std::string& model_id)
    {
        // Older connections stored the model name. Upgrade only that model's alias, and never
        // replace a model the printer itself advertised.
        if (!model_id.empty() && machine.printer_agent_id == agent_id && machine.printer_type == model_name &&
            machine.printer_type != model_id && !machine.has_advertised_printer_model()) {
            machine.printer_type = model_id;
            seed_agent_device_identity(m_agent, machine.printer_agent_id, machine);
            update_local_machine(machine, get_app_config());
        }
    }

    MachineObject* DeviceManager::find_local_machine_for_host(const std::string& agent_id, std::string& dev_id) const
    {
        if (MachineObject* machine = get_local_machine(dev_id))
            return machine;
        for (const auto& [id, machine] : localMachineList) {
            if (machine && machine->printer_agent_id == agent_id && machine->get_dev_ip() == dev_id) {
                dev_id = id;
                return machine;
            }
        }
        return nullptr;
    }

    bool DeviceManager::local_machine_needs_rebind(const MachineObject& machine, const std::string& agent_id)
    {
        if (machine.printer_agent_id == agent_id)
            return false;
        if (machine.printer_agent_id == ORCA_PRINTER_AGENT_ID)
            return true;
        return machine.printer_agent_id != BBL_PRINTER_AGENT_ID && machine.is_lan_mode_printer() &&
               machine.get_dev_id() == machine.get_dev_ip();
    }

    DeviceManager::~DeviceManager()
    {
        if (m_refresher)
            delete m_refresher;

        for (auto it = localMachineList.begin(); it != localMachineList.end(); it++)
        {
            if (it->second)
            {
                delete it->second;
                it->second = nullptr;
            }
        }
        localMachineList.clear();

        for (auto it = userMachineList.begin(); it != userMachineList.end(); it++)
        {
            if (it->second)
            {
                delete it->second;
                it->second = nullptr;
            }
        }
        userMachineList.clear();
    }

    void DeviceManager::set_agent(NetworkAgent* agent)
    {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": updating agent for "
                                << localMachineList.size() << " local and "
                                << userMachineList.size() << " user machines";

        // First real agent after an agent-less construction (network plugin wasn't ready at
        // startup): run the persisted-LAN-printer load the constructor had to skip. See
        // load_local_machines_from_config().
        const bool first_real_agent = (m_agent == nullptr && agent != nullptr);
        m_agent = agent;

        std::lock_guard<std::mutex> lock(listMutex);
        for (auto& it : localMachineList) {
            if (it.second) {
                it.second->set_agent(agent);
            }
        }
        for (auto& it : userMachineList) {
            if (it.second) {
                it.second->set_agent(agent);
            }
        }

        if (first_real_agent) {
            load_local_machines_from_config();
        }
        for (auto& it : localMachineList)
            if (it.second)
                seed_agent_device_identity(agent, it.second->printer_agent_id, *it.second);
        for (auto& it : userMachineList)
            if (it.second)
                seed_agent_device_identity(agent, it.second->printer_agent_id, *it.second);
    }

    std::string DeviceManager::get_current_printer_agent_id() const
    {
        if (!m_agent)
            return "";
        auto printer_agent = m_agent->get_printer_agent();
        return printer_agent ? printer_agent->get_agent_info().id : "";
    }

    std::string DeviceManager::get_current_cloud_provider() const
    {
        const std::string agent_id = get_current_printer_agent_id();
        if (!agent_id.empty())
            return agent_id == BBL_PRINTER_AGENT_ID ? BBL_CLOUD_PROVIDER : ORCA_CLOUD_PROVIDER;
        return GUI::wxGetApp().get_printer_cloud_provider();
    }

    void DeviceManager::EnableMultiMachine(bool enable)
    {
        m_agent->enable_multi_machine(enable);
        m_enable_mutil_machine = enable;
    }

    void DeviceManager::start_refresher() { if (m_refresher) m_refresher->Start(); }
    void DeviceManager::stop_refresher() { if (m_refresher) m_refresher->Stop(); }


    void DeviceManager::keep_alive()
    {
        MachineObject* obj = this->get_selected_machine();
        if (obj)
        {
            if (obj->keep_alive_count == 0)
            {
                obj->last_keep_alive = std::chrono::system_clock::now();
            }
            obj->keep_alive_count++;
            std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
            auto internal = std::chrono::duration_cast<std::chrono::milliseconds>(start - obj->last_keep_alive);
            if (internal.count() > TIMEOUT_FOR_KEEPALIVE && (internal.count() < 1000 * 60 * 60 * 300))
            {
                BOOST_LOG_TRIVIAL(info) << "keep alive = " << internal.count() << ", count = " << obj->keep_alive_count;
                obj->command_request_push_all();
                obj->last_keep_alive = start;
            }
            else if (obj->m_push_count == 0)
            {
                BOOST_LOG_TRIVIAL(info) << "keep alive = " << internal.count() << ", push_count = 0, count = " << obj->keep_alive_count;
                obj->command_request_push_all();
                obj->last_keep_alive = start;
            }
        }
    }

    void DeviceManager::check_pushing()
    {
        keep_alive();
        MachineObject* obj = this->get_selected_machine();
        if (!obj) {
            BOOST_LOG_TRIVIAL(warning) << "DeviceManager::check_pushing selected machine not found";
            return;
        }

        std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
        auto internal = std::chrono::duration_cast<std::chrono::milliseconds>(start - obj->last_update_time);

        if (obj->probed_when_silent())
        {
            if (internal.count() > TIMEOUT_FOR_STRAT && internal.count() < 1000 * 60 * 60 * 300)
            {
                BOOST_LOG_TRIVIAL(info) << "command_pushing: diff = " << internal.count();
                obj->command_pushing("start");
            }
        }
    }

    void DeviceManager::on_machine_alive(std::string json_str, const std::string& agent_id)
    {
        try {
            bool refresh_web_view = false;
            json j = json::parse(json_str);
            std::string dev_name        = j["dev_name"].get<std::string>();
            std::string dev_id          = j["dev_id"].get<std::string>();
            std::string dev_ip          = j["dev_ip"].get<std::string>();
            std::string printer_type_str= j["dev_type"].get<std::string>();
            std::string printer_signal  = j["dev_signal"].get<std::string>();
            std::string connect_type    = j["connect_type"].get<std::string>();
            std::string bind_state      = j["bind_state"].get<std::string>();
            // An empty dev_type is an agent making no model claim. A nonempty one is a model
            // report: resolve it against installed vendor models. An unrecognized report stays
            // unknown, even though the printer named a model: it warns, and with printer agents on
            // blocks Print and Send only from a printer of another agent than the preset's.
            const bool        model_report_present  = !printer_type_str.empty();
            const std::string reported_printer_type =
                model_report_present ? DevPrinterConfigUtil::resolve_printer_model_id(printer_type_str) : std::string();
            const bool        clear_printer_model   = model_report_present && reported_printer_type.empty();

            // Passive discovery must not replace another agent's binding, saved or connected, nor its
            // cloud record unless the finder is live. Only a device nobody owns yet, or the finder's own,
            // is updated, except that the live agent takes over a record another agent merely found or
            // fetched. A deliberate rebind goes through insert_local_device() by the agent the user selected.
            // With cross-agent selection a device saved without an agent is the preset's agent's, as it is
            // in the printer picker; with it off, any finder still takes it.
            const bool        live_finder    = agent_id == get_current_printer_agent_id();
            const std::string default_owner  = cross_agent_selection() ? default_printer_agent_id() : std::string();
            const auto        owned_by_other = [&agent_id, &default_owner](const std::string& owner) {
                const std::string& resolved = owner.empty() ? default_owner : owner;
                return !resolved.empty() && resolved != agent_id;
            };
            // Agents keep reporting a device, so each refusal is logged once, naming the resolved owner.
            const auto refuse = [&](const char* record, const std::string& owner) {
                if (m_refused_discoveries.emplace(dev_id, agent_id).second)
                    BOOST_LOG_TRIVIAL(warning) << "Ignoring discovery from agent " << agent_id << " for a " << record << " owned by agent "
                                               << (owner.empty() ? default_owner : owner) << ": " << dev_id;
            };
            // With cross-agent selection, a device saved without an owner takes the finder only in memory: saving
            // it would keep a guessed owner and the announced name, and only a successful connect saves the owner.
            bool keep_saved_record = false;
            if (AppConfig* config = get_app_config()) {
                const auto& machines = config->get_local_machines();
                auto it = machines.find(dev_id);
                if (it != machines.end() && owned_by_other(it->second.printer_agent_id)) {
                    refuse("saved device", it->second.printer_agent_id);
                    return;
                }
                keep_saved_record = cross_agent_selection() && it != machines.end() && it->second.printer_agent_id.empty();
            }
            const auto local = localMachineList.find(dev_id);
            if (local != localMachineList.end() && owned_by_other(local->second->printer_agent_id)) {
                const bool connected = dev_id == selected_machine || dev_id == local_selected_machine;
                if (connected || !live_finder) {
                    refuse("device", local->second->printer_agent_id);
                    return;
                }
            }
            if (local == localMachineList.end() && !live_finder) {
                if (auto user = userMachineList.find(dev_id); user != userMachineList.end() && owned_by_other(user->second->printer_agent_id)) {
                    refuse("cloud device", user->second->printer_agent_id);
                    return;
                }
            }

            if (connect_type == "farm") {
                connect_type ="lan";
                bind_state   = "free";
            }

            std::string sec_link = "";
            std::string ssdp_version = "";
            if (j.contains("sec_link")) {
                sec_link = j["sec_link"].get<std::string>();
            }
            if (j.contains("ssdp_version")) {
                ssdp_version = j["ssdp_version"].get<std::string>();
            }
            std::string connection_name = "";
            if (j.contains("connection_name")) {
                connection_name = j["connection_name"].get<std::string>();
            }

            MachineObject* obj;

            /* update userMachineList info */
            auto it = userMachineList.find(dev_id);
            if (it != userMachineList.end() && (live_finder || !owned_by_other(it->second->printer_agent_id))) {
                // The entry takes the finder as its owner, so agent-scoped lists show it: an unowned one,
                // or one fetched while another agent was live.
                it->second->printer_agent_id = agent_id;
                const std::string announced_ip = keep_stored_tls_scheme(it->second->get_dev_ip(), dev_ip);
                if (it->second->get_dev_ip() != announced_ip ||
                    it->second->bind_state != bind_state ||
                    it->second->bind_sec_link != sec_link ||
                    it->second->dev_connection_type != connect_type ||
                    it->second->bind_ssdp_version != ssdp_version)
                {
                    if (it->second->bind_state != bind_state) {
                        OnMachineBindStateChanged(it->second, bind_state);
                    }

                    it->second->set_dev_ip(announced_ip);
                    it->second->bind_state          = bind_state;
                    it->second->bind_sec_link       = sec_link;
                    it->second->dev_connection_type = connect_type;
                    it->second->bind_ssdp_version   = ssdp_version;
                    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " UpdateUserMachineInfo"
                        << ", dev_id= " << dev_id
                        << ", ip = "  << announced_ip
                        << ", printer_name= " << dev_name
                        << ", con_type= " << connect_type << ", signal= " << printer_signal
                        << ", bind_state= " << bind_state;
                }
            }

            /* update localMachineList */
            it = localMachineList.find(dev_id);
            AppConfig* config = get_app_config();

            if (it != localMachineList.end()) {
                // update properties
                /* ip changed */
                obj = it->second;
                // A fresh discovery brings a printer the user removed back to the list, locked.
                if (obj->is_access_revoked())
                    obj->clear_access_revocation();
                // An unowned entry takes the finder as its owner; its model was not advertised by it.
                if (obj->printer_agent_id != agent_id) {
                    obj->printer_model_advertised = false;
                    obj->reported_printer_model.clear();
                }
                obj->printer_agent_id = agent_id;
                if (model_report_present)
                    obj->reported_printer_model = printer_type_str;
                const bool model_changed =
                    model_report_present &&
                    (clear_printer_model ? (!obj->printer_type.empty() || obj->printer_model_advertised)
                                         : (obj->printer_type != reported_printer_type || !obj->printer_model_advertised));

                const std::string announced_ip = keep_stored_tls_scheme(obj->get_dev_ip(), dev_ip);
                if (obj->get_dev_ip().compare(announced_ip) != 0) {
                    if ( connection_name.empty() ) {
                        BOOST_LOG_TRIVIAL(info) << "MachineObject IP changed from " << obj->get_dev_ip()
                                                << " to " << announced_ip;
                        obj->set_dev_ip(announced_ip);
                        refresh_web_view = true;
                    }
                    else {
                        if ( obj->dev_connection_name.empty() || obj->dev_connection_name.compare(connection_name) == 0) {
                            BOOST_LOG_TRIVIAL(info) << "MachineObject IP changed from " << obj->get_dev_ip()
                                                    << " to " << announced_ip << " connection_name is " << connection_name;
                            if(obj->dev_connection_name.empty()){obj->dev_connection_name = connection_name;}
                            obj->set_dev_ip(announced_ip);
                            refresh_web_view = true;
                        }
                    }
                    /* ip changed reconnect mqtt */
                }

                if (obj->wifi_signal != printer_signal ||
                    obj->dev_connection_type != connect_type ||
                    obj->bind_state != bind_state ||
                    obj->bind_sec_link != sec_link ||
                    obj->bind_ssdp_version != ssdp_version ||
                    model_changed)
                {
                    if (obj->dev_connection_type != connect_type ||
                        obj->bind_state != bind_state ||
                        obj->bind_sec_link != sec_link ||
                        obj->bind_ssdp_version != ssdp_version ||
                        model_changed)
                    {
                        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " UpdateLocalMachineInfo"
                            << ", dev_id= " << dev_id
                            << ", ip = " << dev_ip
                            << ", printer_name= " << dev_name
                            << ", con_type= " << connect_type << ", signal= " << printer_signal
                            << ", bind_state= " << bind_state;
                    }
                    else
                    {
                        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " UpdateLocalMachineInfo_WIFI"
                            << ", dev_id= " << dev_id
                            << ", ip = "  << dev_ip
                            << ", printer_name= " << dev_name
                            << ", con_type= " << connect_type << ", signal= " << printer_signal
                            << ", bind_state= " << bind_state;
                    }

                    obj->wifi_signal         = printer_signal;
                    obj->dev_connection_type = connect_type;
                    obj->bind_state          = bind_state;
                    obj->bind_sec_link       = sec_link;
                    obj->bind_ssdp_version   = ssdp_version;
                    if (model_report_present) {
                        obj->printer_type             = reported_printer_type;
                        obj->printer_model_advertised = !reported_printer_type.empty();
                    }
                }

                // U0 firmware
                if (obj->dev_connection_type.empty() && obj->bind_state.empty())
                    obj->bind_state = "free";

                obj->last_alive = Slic3r::Utils::get_current_time_utc();
                // Route through set_online_state() (rather than writing m_is_online directly) so the
                // DeviceOnline lifecycle event fires consistently; same effective value/behavior
                // here since the object was already online in the common case.
                obj->set_online_state(true);
                obj->set_dev_name(dev_name);
                seed_agent_device_identity(m_agent, obj->printer_agent_id, *obj);
                /* if (!obj->dev_ip.empty()) {
                Slic3r::GUI::wxGetApp().app_config->set_str("ip_address", obj->dev_id, obj->dev_ip);
                Slic3r::GUI::wxGetApp().app_config->save();
                }*/
            }
            else {
                /* insert a new machine */
                obj = new MachineObject(this, m_agent, dev_name, dev_id, dev_ip);
                obj->printer_agent_id          = agent_id;
                obj->printer_type              = reported_printer_type;
                obj->printer_model_advertised  = !reported_printer_type.empty();
                obj->reported_printer_model    = printer_type_str;
                seed_agent_device_identity(m_agent, obj->printer_agent_id, *obj);
                if (clear_printer_model)
                    BOOST_LOG_TRIVIAL(warning) << "Printer identity: unrecognized advertised model, leaving printer_type unknown: "
                                               << printer_type_str;
                obj->wifi_signal = printer_signal;
                obj->dev_connection_type = connect_type;
                obj->bind_state     = bind_state;
                obj->bind_sec_link  = sec_link;
                obj->dev_connection_name = connection_name;
                obj->bind_ssdp_version = ssdp_version;
                // Discovery establishes the initial reachability state. Do not report it as an
                // online transition; DeviceDiscovered below is the lifecycle event for a new
                // device. Subsequent updates route through set_online_state(), so a known device
                // still emits DeviceOnline/DeviceOffline when its reachability actually changes.
                obj->m_is_online = true;

                //load access code
                if (config) {
                    obj->set_access_code(get_access_code_with_legacy_fallback(config, dev_id, obj->printer_agent_id), false);
                    obj->set_ca_file(get_stored_ca_file(config, dev_id, obj->printer_agent_id), false);
                }
                localMachineList.insert(std::make_pair(dev_id, obj));
                refresh_web_view = true;

                /* if (!obj->dev_ip.empty()) {
                Slic3r::GUI::wxGetApp().app_config->set_str("ip_address", obj->dev_id, obj->dev_ip);
                Slic3r::GUI::wxGetApp().app_config->save();
                }*/
                BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " New Machine, dev_id= " << dev_id
                    << ", ip = " << dev_ip <<", printer_name = " << dev_name
                    << ", con_type= " << connect_type <<", signal= " << printer_signal << ", bind_state= " << bind_state;

                // First discovery of a genuinely new device (not a periodic SSDP/heartbeat update to
                // an already-known one, which is handled in the branch above).
                {
                    LifecycleEventContext ctx;
                    ctx.name = dev_id;
                    ctx.code = LifecycleEvtCode::Ok;
                    fire_lifecycle_event(LifecycleEvent::DeviceDiscovered, ctx);
                }
            }
            if (!keep_saved_record)
                update_local_machine(*obj, config);
            if (refresh_web_view)
                refresh_printer_web_view();
        }
        catch (...) {
            ;
        }
    }

    MachineObject* DeviceManager::insert_local_device(const BBLocalMachine& machine,
        std::string connection_type, std::string bind_state,
        std::string version, std::string access_code, bool model_advertised, const std::string& agent_id)
    {
        const std::string owner = agent_id.empty() ? get_current_printer_agent_id() : agent_id;
        MachineObject* obj;
        bool           agent_changed = false;
        auto           it            = localMachineList.find(machine.dev_id);
        if (it != localMachineList.end()) {
            obj = it->second;
            obj->set_dev_ip(machine.dev_ip);
            // insert_local_device is called by the active agent, so a reused entry must follow
            // that agent as well; otherwise the agent-scoped printer list hides it.
            agent_changed         = obj->printer_agent_id != owner;
            if (agent_changed) {
                obj->printer_model_advertised = false;
                obj->reported_printer_model.clear();
            }
            obj->printer_agent_id = owner;
        } else {
            obj = new MachineObject(this, m_agent, machine.dev_name, machine.dev_id, machine.dev_ip);
            obj->printer_agent_id = owner;
            localMachineList.insert(std::make_pair(machine.dev_id, obj));
        }
        // A supplied model is trusted as the printer's own only when the caller marks it as an
        // advertisement and it resolves against the installed vendor model registry. A preset or
        // manual value may be kept for display, but stays unverified so compatibility and preset
        // sync do not treat it as confirmed. Without a supplied model, a Bambu printer gets the C11
        // fallback, also unverified; other agents keep the model they already had.
        if (!machine.printer_type.empty()) {
            const std::string resolved_model = DevPrinterConfigUtil::resolve_printer_model_id(machine.printer_type);
            if (model_advertised) {
                obj->printer_type             = resolved_model;
                obj->printer_model_advertised = !resolved_model.empty();
                obj->reported_printer_model   = machine.printer_type;
            } else {
                obj->printer_type             = resolved_model.empty() ? machine.printer_type : resolved_model;
                obj->printer_model_advertised = false;
                obj->reported_printer_model.clear();
            }
        } else if (obj->printer_agent_id == BBL_PRINTER_AGENT_ID) {
            obj->printer_type             = _parse_printer_type("C11");
            obj->printer_model_advertised = false;
            obj->reported_printer_model.clear();
        }
        seed_agent_device_identity(m_agent, obj->printer_agent_id, *obj);
        obj->dev_connection_type = connection_type == "farm" ? "lan":connection_type;
        obj->bind_state          = connection_type == "farm" ? "free":bind_state;
        obj->bind_sec_link = "secure";
        obj->bind_ssdp_version = version;
        obj->m_is_online = true;
        obj->last_alive = Slic3r::Utils::get_current_time_utc();
        obj->set_access_code(access_code, false);
        if ((agent_changed || obj->get_ca_file().empty()) && get_app_config())
            obj->set_ca_file(get_stored_ca_file(get_app_config(), machine.dev_id, obj->printer_agent_id), false);

        update_local_machine(*obj, get_app_config());

        return obj;
    }

    void DeviceManager::update_local_machine(const MachineObject& m)
    {
        update_local_machine(m, GUI::wxGetApp().app_config);
    }

    int DeviceManager::query_bind_status(std::string& msg, const std::string& provider)
    {
        if (!m_agent)
        {
            msg = "";
            return -1;
        }

        BOOST_LOG_TRIVIAL(trace) << "DeviceManager::query_bind_status";
        std::map<std::string, MachineObject*>::iterator it;
        std::vector<std::string> query_list;
        for (it = localMachineList.begin(); it != localMachineList.end(); it++)
        {
            query_list.push_back(it->first);
        }

        unsigned int http_code;
        std::string http_body;
        int result = m_agent->query_bind_status(query_list, &http_code, &http_body, provider);

        if (result < 0)
        {
            msg = (boost::format("code=%1%,body=%2") % http_code % http_body).str();
        }
        else
        {
            msg = "";
            try
            {
                json j = json::parse(http_body);
                if (j.contains("bind_list"))
                {

                    for (auto& item : j["bind_list"])
                    {
                        auto it = localMachineList.find(item["dev_id"].get<std::string>());
                        if (it != localMachineList.end())
                        {
                            if (!item["user_id"].is_null())
                                it->second->bind_user_id = item["user_id"].get<std::string>();
                            if (!item["user_name"].is_null())
                                it->second->bind_user_name = item["user_name"].get<std::string>();
                            else
                                it->second->bind_user_name = "Free";
                        }
                    }
                }
            }
            catch (...)
            {
                ;
            }
        }
        return result;
    }

    MachineObject* DeviceManager::get_user_machine(std::string dev_id, const std::string& provider)
    {
        if (!m_agent || !m_agent->is_user_login(provider))
        {
            return nullptr;
        }

        std::map<std::string, MachineObject*>::iterator it = userMachineList.find(dev_id);
        if (it == userMachineList.end()) return nullptr;
        return it->second;
    }

    MachineObject* DeviceManager::get_my_machine(std::string dev_id)
    {
        auto list = get_my_machine_list(get_current_printer_agent_id());
        auto it = list.find(dev_id);
        if (it != list.end())
        {
            return it->second;
        }
        return nullptr;
    }

    void DeviceManager::clean_user_info(bool keep_local_selection)
    {
        BOOST_LOG_TRIVIAL(trace) << "DeviceManager::clean_user_info";
        const std::string previous_selected_machine = selected_machine;
        const bool keep_selected_machine = keep_local_selection &&
            !selected_machine.empty() &&
            localMachineList.find(selected_machine) != localMachineList.end();

        // clean user list
        for (auto it = userMachineList.begin(); it != userMachineList.end(); it++)
        {
            if (it->second)
            {
                it->second->set_access_code("");
                delete it->second;
                it->second = nullptr;
            }
        }
        userMachineList.clear();
        // A machine list that arrives for the signed-out account must not reselect its printer.
        m_restore_last_machine = false;

        if (!keep_selected_machine) {
            // The printer signing out deselects is not reconnected at the next start either. Its
            // connection type can't tell which that is: a Bambu account printer LAN discovery never
            // saw has none.
            if (!selected_machine.empty()) {
                record_user_last_machine("");
                record_last_connected_printer("");
            }
            selected_machine = "";
            local_selected_machine = "";
        }

        OnSelectedMachineChanged(previous_selected_machine, selected_machine);
    }

    void DeviceManager::clear_other_devices()
    {
        // Device entries are now scoped by printer_agent_id when they are presented. Keep
        // agent-owned discoveries across a switch so agents without automatic discovery (and
        // plugins whose devices have not received an access code yet) do not lose their list.
        // Entries without an owner are legacy/unscoped and cannot safely be shown, unless cross-agent
        // selection lists them under the preset's agent.
        const bool keep_unowned = cross_agent_selection();
        for (auto it = localMachineList.begin(); it != localMachineList.end();)
        {
            if (!it->second || (!keep_unowned && it->second->printer_agent_id.empty()))
            {
                delete it->second;
                it = localMachineList.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    bool DeviceManager::set_selected_machine(std::string dev_id, bool record_connection)
    {
        // A single connected printer: the previous one is disconnected before the new one is
        // connected, whichever agent owns either.
        assert(wxTheApp == nullptr || wxThread::IsMain());
        m_restore_last_machine = false; // any selection settles a pending restore_last_machine()
        m_restoring_printer.clear();    // and ends the startup reconnect's wait, a reselect by hand included
        BOOST_LOG_TRIVIAL(info) << "set_selected_machine=" << dev_id
            << " cur_selected=" << selected_machine;
        auto my_machine_list = get_selectable_machine_list();
        auto it = my_machine_list.find(dev_id);
        BOOST_LOG_TRIVIAL(trace) << "Orca diagnostic: set_selected_machine lookup dev_id=" << dev_id
                                << " found=" << (it != my_machine_list.end())
                                << " my_machine_count=" << my_machine_list.size()
                                << " current_agent=" << get_current_printer_agent_id()
                                << " provider=" << GUI::wxGetApp().get_printer_cloud_provider();
        if (it != my_machine_list.end() && it->second) {
            BOOST_LOG_TRIVIAL(trace) << "Orca diagnostic: target machine dev_id=" << it->second->get_dev_id()
                                    << " printer_agent_id=" << it->second->printer_agent_id
                                    << " connection_type=" << it->second->connection_type()
                                    << " dev_connection_type=" << it->second->dev_connection_type;
        } else if (!dev_id.empty()) {
            BOOST_LOG_TRIVIAL(warning) << "Orca diagnostic: target machine was not found in the selectable machine list";
            return false;
        }

        // A printer of another agent needs its agent resolved before anything is torn down, so one
        // that cannot be resolved leaves the current connection alone.
        std::shared_ptr<IPrinterAgent> target_agent;
        if (cross_agent_selection() && it != my_machine_list.end() && it->second && m_agent) {
            const std::string owner = printer_owner_agent_id(*it->second);
            if (!owner.empty() && owner != get_current_printer_agent_id()) {
                target_agent = m_agent->agent_for(owner);
                if (!target_agent) {
                    BOOST_LOG_TRIVIAL(warning) << "set_selected_machine: no printer agent " << owner << " for dev_id=" << dev_id;
                    return false;
                }
            }
        }
        // The application hears of the new agent once the selection it belongs to is stored.
        auto notify_agent_changed = [this, &target_agent] {
            if (target_agent)
                m_agent->notify_printer_agent_changed();
        };

        // A pick still waiting for its connect result gives up its guessed agent once a new selection is
        // certain. A copy: the call clears m_unconfirmed_owner.
        if (const std::string unconfirmed = m_unconfirmed_owner; !unconfirmed.empty() && unconfirmed != dev_id)
            on_printer_connect_result(unconfirmed, false);

        // disconnect last if dev_id difference from previous one
        auto last_selected = my_machine_list.find(selected_machine);
        if (last_selected != my_machine_list.end() && selected_machine != dev_id)
            disconnect_machine(*last_selected->second);

        if (target_agent)
            m_agent->set_printer_agent(target_agent);

        // A printer saved without an agent takes the one it connects through, so the agent-scoped lookups,
        // the connect result's among them, find it. It is saved under it once the connect succeeds.
        if (cross_agent_selection() && it != my_machine_list.end() && it->second->printer_agent_id.empty()) {
            it->second->printer_agent_id = get_current_printer_agent_id();
            m_unconfirmed_owner          = dev_id;
        }

        if (m_agent && it != my_machine_list.end() && it->second)
            seed_agent_device_identity(m_agent, printer_owner_agent_id(*it->second), *it->second);

        // connect curr
        if (it != my_machine_list.end())
        {
            if (selected_machine == dev_id)
            {
                // same dev_id, cloud => reset update time
                if (it->second->connection_type() != "lan")
                {
                    BOOST_LOG_TRIVIAL(info) << "set_selected_machine: same cloud machine, dev_id =" << dev_id
                        << ", just reset update time";

                    // only reset update time
                    it->second->reset_update_time();

                    // check subscribe state
                    Slic3r::GUI::wxGetApp().on_start_subscribe_again(dev_id);

                    notify_agent_changed();
                    return true;
                }
                // same dev_id, lan => disconnect and reconnect
                else
                {
                    // Orca: unless a Bambu printer's connect is still in flight. Tearing that down
                    // mid-flight is what the 02.08 network plugin does not survive, and re-picking the
                    // printer a restore just reconnected is the quickest way there. Only Bambu: the
                    // Moonraker agents report no failed connect, so their flag would never clear and
                    // re-picking the printer would no longer retry it. The Bambu plugin gives up on a
                    // connect it can't make after about 24 s; one still unanswered after 60 s stops
                    // counting, so a plugin version that drops the result can't block retries for good.
                    if (it->second->printer_agent_id == BBL_PRINTER_AGENT_ID && it->second->get_lan_mode_connection_state() &&
                        std::chrono::steady_clock::now() - m_lan_connect_started < std::chrono::seconds(60)) {
                        BOOST_LOG_TRIVIAL(info) << "set_selected_machine: same lan machine, dev_id =" << dev_id
                            << ", its connect is still in flight, keep it";
                        notify_agent_changed();
                        return true;
                    }

                    BOOST_LOG_TRIVIAL(info) << "set_selected_machine: same lan machine, dev_id =" << dev_id
                        << ", disconnect and reconnect";

                    // lan mode printer reconnect printer
                    if (m_agent)
                    {
                        m_agent->disconnect_printer();
                        it->second->reset();

                        it->second->connect();
                        it->second->set_lan_mode_connection_state(true);
                        m_lan_connect_started = std::chrono::steady_clock::now();
                    }
                }
            }
            else
            {
                if (m_agent)
                {
                    if (it->second->connection_type() != "lan" || it->second->connection_type().empty())
                    {
                        // diff dev_id, cloud => set_user_selected_machine(new)
                        BOOST_LOG_TRIVIAL(info) << "set_selected_machine: select new cloud machine, dev_id =" << dev_id;
                        const int result = m_agent->set_user_selected_machine(dev_id);
                        BOOST_LOG_TRIVIAL(trace) << "Orca diagnostic: set new cloud selection dev_id="
                                                << dev_id << " result=" << result;
                        it->second->reset();
                    }
                    else
                    {
                        BOOST_LOG_TRIVIAL(info) << "set_selected_machine: select new lan machine, dev_id =" << dev_id;
                        it->second->reset();
                        it->second->connect();
                        it->second->set_lan_mode_connection_state(true);
                        m_lan_connect_started = std::chrono::steady_clock::now();
                    }
                }
            }
            for (auto& data : it->second->m_nozzle_filament_data)
            {
                data.second.checked_filament.clear();
            }
        }

        const bool selection_changed = selected_machine != dev_id;
        if (selection_changed) {
            OnSelectedMachineChanged(selected_machine, dev_id);
        }

        selected_machine = dev_id;
        record_user_last_machine(selected_machine);
        if (record_connection)
            record_last_connected_printer(selected_machine);
        if (selection_changed) {
            // Selection may complete after an agent switch and after the web page was shown.
            // Resolve the current selection on the GUI thread, not the outgoing machine here.
            refresh_printer_web_view();
        }
        notify_agent_changed();
        BOOST_LOG_TRIVIAL(trace) << "Orca diagnostic: DeviceManager selection complete selected_machine="
                                << selected_machine;
        return true;
    }

    void DeviceManager::deselect_for_agent_swap()
    {
        const std::string last_machine = get_user_last_machine();
        set_selected_machine("", false);
        record_user_last_machine(last_machine);
    }

    void DeviceManager::disconnect_machine(const MachineObject& obj)
    {
        if (obj.connection_type() == "lan") {
            m_agent->disconnect_printer();
        } else if (obj.connection_type() == "cloud") {
            const int result = m_agent->set_user_selected_machine("");
            BOOST_LOG_TRIVIAL(trace) << "Orca diagnostic: cleared previous cloud selection dev_id="
                                    << obj.get_dev_id() << " result=" << result;
        }
    }

    bool DeviceManager::cross_agent_selection() const
    {
        const AppConfig* config = get_app_config();
        return config && config->get_bool("use_printer_agents");
    }

    std::map<std::string, MachineObject*> DeviceManager::get_selectable_machine_list()
    {
        if (!cross_agent_selection())
            return get_my_machine_list(get_current_printer_agent_id());

        // A printer whose agent is no longer registered has none to connect through. The live agent's own
        // stay, so a printer it still has connected can be deselected.
        const std::string live_agent = get_current_printer_agent_id();
        auto list = get_my_machine_list("");
        for (auto it = list.begin(); it != list.end();) {
            const std::string owner = printer_owner_agent_id(*it->second);
            if (owner.empty() || (owner != live_agent && !NetworkAgentFactory::get_printer_agent_info(owner)))
                it = list.erase(it);
            else
                ++it;
        }
        return list;
    }

    std::string DeviceManager::default_printer_agent_id() const
    {
        if (!cross_agent_selection())
            return get_current_printer_agent_id();
        return m_preset_printer_agent_fn ? m_preset_printer_agent_fn() : std::string();
    }

    std::string DeviceManager::printer_owner_agent_id(const MachineObject& obj) const
    {
        return obj.printer_agent_id.empty() && cross_agent_selection() ? default_printer_agent_id() : obj.printer_agent_id;
    }

    bool DeviceManager::can_auto_select(const MachineObject& obj) const
    {
        return !cross_agent_selection() || !obj.printer_agent_id.empty();
    }

    void DeviceManager::on_printer_connect_result(const std::string& dev_id, bool connected)
    {
        if (dev_id.empty() || dev_id != m_unconfirmed_owner)
            return;
        m_unconfirmed_owner.clear();
        MachineObject* obj = get_local_machine(dev_id);
        if (!obj)
            return;
        // Saved only with cross-agent selection; the guess is taken away in every other case.
        if (connected && cross_agent_selection())
            update_local_machine(*obj, get_app_config());
        else
            obj->printer_agent_id.clear();
    }

    MachineObject* DeviceManager::get_print_target()
    {
        return get_selected_machine();
    }

    std::vector<MachineObject*> DeviceManager::get_connected_machines()
    {
        MachineObject* selected = get_selected_machine();
        return selected ? std::vector<MachineObject*>{selected} : std::vector<MachineObject*>{};
    }

    MachineObject* DeviceManager::get_selected_machine()
    {
        if (selected_machine.empty()) return nullptr;

        // The cloud account follows the live agent when the page selects across agents; the
        // preset names an agent that need not be the selected printer's.
        const std::string provider = cross_agent_selection() ? get_current_cloud_provider() : GUI::wxGetApp().get_printer_cloud_provider();
        MachineObject* obj = get_user_machine(selected_machine, provider);
        if (obj)
            return obj;

        // return local machine has access code
        auto it = localMachineList.find(selected_machine);
        if (it != localMachineList.end())
        {
            if (it->second->has_access_right())
                return it->second;
        }
        return nullptr;
    }

    void DeviceManager::add_user_subscribe()
    {
        /* user machine */
        std::vector<std::string> dev_list;
        for (auto it = userMachineList.begin(); it != userMachineList.end(); it++)
        {
            dev_list.push_back(it->first);
            BOOST_LOG_TRIVIAL(trace) << "add_user_subscribe: " << it->first;
        }
        const int result = m_agent->add_subscribe(dev_list);
        BOOST_LOG_TRIVIAL(trace) << "Orca diagnostic: add_user_subscribe count=" << dev_list.size()
                                << " result=" << result;
    }


    void DeviceManager::del_user_subscribe()
    {
        /* user machine */
        std::vector<std::string> dev_list;
        for (auto it = userMachineList.begin(); it != userMachineList.end(); it++)
        {
            dev_list.push_back(it->first);
            BOOST_LOG_TRIVIAL(trace) << "del_user_subscribe: " << it->first;
        }
        const int result = m_agent->del_subscribe(dev_list);
        BOOST_LOG_TRIVIAL(trace) << "Orca diagnostic: del_user_subscribe count=" << dev_list.size()
                                << " result=" << result;
    }

    void DeviceManager::subscribe_device_list(std::vector<std::string> dev_list)
    {
        std::vector<std::string> unsub_list;
        subscribe_list_cache.clear();
        for (auto& it : subscribe_list_cache)
        {
            if (it != selected_machine)
            {
                unsub_list.push_back(it);
                BOOST_LOG_TRIVIAL(trace) << "subscribe_device_list: unsub dev id = " << it;
            }
        }
        BOOST_LOG_TRIVIAL(trace) << "subscribe_device_list: unsub_list size = " << unsub_list.size();

        if (!selected_machine.empty())
        {
            subscribe_list_cache.push_back(selected_machine);
        }
        for (auto& it : dev_list)
        {
            subscribe_list_cache.push_back(it);
            BOOST_LOG_TRIVIAL(trace) << "subscribe_device_list: sub dev id = " << it;
        }
        BOOST_LOG_TRIVIAL(trace) << "subscribe_device_list: sub_list size = " << subscribe_list_cache.size();
        if (!unsub_list.empty())
            m_agent->del_subscribe(unsub_list);
        if (!dev_list.empty())
            m_agent->add_subscribe(subscribe_list_cache);
    }

    void DeviceManager::reselect_cloud_machine()
    {
        if (!m_agent)
            return;

        // The selection is a cloud subscription, and a LAN printer has none. Selecting one makes the
        // Bambu network plugin unsubscribe the device, which drops the LAN session that connected it:
        // a connect still in flight fails, and one that already succeeded stays down with no connect
        // result to say so.
        const std::string dev_id = m_agent->get_user_selected_machine();
        const MachineObject* obj = get_my_machine(dev_id);
        if (obj && obj->is_lan_mode_printer())
            return;

        m_agent->set_user_selected_machine(dev_id);
    }

    std::map<std::string, MachineObject*> DeviceManager::get_my_machine_list(const std::string& agent_id)
    {
        std::map<std::string, MachineObject*> result;

        for (auto it = userMachineList.begin(); it != userMachineList.end(); it++)
        {
            if (!it->second || (!agent_id.empty() && it->second->printer_agent_id != agent_id))
                continue;

            if (!it->second->is_lan_mode_printer())
            {
                result.insert(std::make_pair(it->first, it->second));
            }
        }

        for (auto it = localMachineList.begin(); it != localMachineList.end(); it++)
        {
            if (!it->second || (!agent_id.empty() && it->second->printer_agent_id != agent_id))
                continue;

            if (it->second->has_access_right() && it->second->is_avaliable() && it->second->is_lan_mode_printer())
            {
                // remove redundant in userMachineList
                if (result.find(it->first) == result.end())
                {
                    result.emplace(std::make_pair(it->first, it->second));
                }
            }
        }
        return result;
    }

    std::map<std::string, MachineObject*> DeviceManager::get_my_cloud_machine_list(const std::string& agent_id)
    {
        std::map<std::string, MachineObject*> result;
        for (auto it = userMachineList.begin(); it != userMachineList.end(); it++)
        {
            if (!it->second || (!agent_id.empty() && it->second->printer_agent_id != agent_id))
                continue;

            if (!it->second->is_lan_mode_printer()) { result.emplace(*it); }
        }
        return result;
    }

    std::string DeviceManager::get_first_online_user_machine() const
    {
        for (auto it = userMachineList.begin(); it != userMachineList.end(); it++)
        {
            if (it->second && it->second->is_online())
            {
                return it->second->get_dev_id();
            }
        }
        return "";
    }

    void DeviceManager::modify_device_name(std::string dev_id, std::string dev_name, const std::string& provider)
    {
        BOOST_LOG_TRIVIAL(trace) << "modify_device_name";
        if (m_agent)
        {
            int result = m_agent->modify_printer_name(dev_id, dev_name, provider);
            if (result == 0)
            {
                update_user_machine_list_info(provider);
            }
        }
    }

    void DeviceManager::parse_user_print_info(std::string body)
    {
        // A pending restore waits for the first accepted list, whoever fetched it. It selects a
        // machine, so it runs once listMutex is released.
        if (read_user_print_info(body) && m_restore_last_machine) {
            m_restore_last_machine = false;
            load_last_machine();
        }
    }

    bool DeviceManager::read_user_print_info(const std::string& body)
    {
        BOOST_LOG_TRIVIAL(trace) << "DeviceManager::parse_user_print_info";
        std::lock_guard<std::mutex> lock(listMutex);

        if (device_subseries.size() <= 0) {
            device_subseries = DevPrinterConfigUtil::get_all_subseries();
            if (device_subseries.size() <= 0) {
                device_subseries.insert(std::pair<std::string, std::vector<std::string>>("", std::vector<std::string>()));
            }
        }

        std::set<std::string> new_list;
        try
        {
            json j = json::parse(body);

            const bool has_request_context = j.contains("provider") && j.contains("agent_id") && j.contains("generation");
            const std::string current_provider = get_current_cloud_provider();
            const std::string provider = j.contains("provider") ? j["provider"].get<std::string>()
                                                                   : current_provider;
            const std::string agent_id = j.contains("agent_id") ? j["agent_id"].get<std::string>()
                                                                  : get_current_printer_agent_id();
            const std::uint64_t generation = j.value("generation", std::uint64_t(0));

            if (has_request_context &&
                (provider != current_provider ||
                 agent_id != get_current_printer_agent_id() ||
                 generation != (m_agent ? m_agent->get_user_machine_list_generation() : 0))) {
                BOOST_LOG_TRIVIAL(debug) << __FUNCTION__ << ": ignoring stale response provider="
                                         << provider << " agent_id=" << agent_id
                                         << " generation=" << generation;
                return false;
            }

#if !BBL_RELEASE_TO_PUBLIC
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": " << j;
#endif

            // Without a device list the response leaves the list as it is, so it is not one.
            const bool has_device_list = j.contains("devices") && !j["devices"].is_null();
            if (has_device_list)
            {
                for (auto& elem : j["devices"])
                {
                    MachineObject* obj = nullptr;
                    std::string dev_id;
                    if (!elem["dev_id"].is_null())
                    {
                        dev_id = elem["dev_id"].get<std::string>();
                        new_list.insert(dev_id);
                    }
                    std::map<std::string, MachineObject*>::iterator iter = userMachineList.find(dev_id);
                    if (iter != userMachineList.end())
                    {
                        /* update field */
                        obj = iter->second;
                        obj->set_dev_id(dev_id);
                        // A device can be rediscovered by a different agent after a preset
                        // switch while retaining the same MachineObject instance.
                        if (obj->printer_agent_id != agent_id) {
                            obj->printer_model_advertised = false;
                            obj->reported_printer_model.clear();
                        }
                        obj->printer_agent_id = agent_id;
                    }
                    else
                    {
                        obj = new MachineObject(this, m_agent, "", "", "");
                        obj->printer_agent_id = agent_id;
                        if (m_agent)
                        {
                            obj->set_bind_status(m_agent->get_user_name(provider));
                        }

                        if (obj->get_dev_ip().empty())
                        {
                            if (AppConfig* config = get_app_config())
                                obj->get_dev_ip() = config->get("ip_address", dev_id);
                        }
                        userMachineList.insert(std::make_pair(dev_id, obj));
                    }

                    if (!obj) continue;

                    // Orca cloud printers are only ever delivered through this REST
                    // account list; tag them so DeviceManager's cloud/lan branches
                    // (subscribe + deselect in set_selected_machine) treat them right.
                    if (provider == ORCA_CLOUD_PROVIDER)
                        obj->dev_connection_type = "cloud";

                    if (!elem["dev_id"].is_null())
                        obj->set_dev_id(elem["dev_id"].get<std::string>());
                    if (!elem["dev_name"].is_null())
                        obj->set_dev_name(elem["dev_name"].get<std::string>());
                    if (!elem["dev_online"].is_null())
                        obj->m_is_online = elem["dev_online"].get<bool>();
                    std::string printer_type;
                    if (elem.contains("dev_model_name") && !elem["dev_model_name"].is_null())
                        printer_type = elem["dev_model_name"].get<std::string>();
                    if (!printer_type.empty()) {
                        for (const auto &pair : device_subseries) {
                            auto it = std::find(pair.second.begin(), pair.second.end(), printer_type);
                            if (it != pair.second.end()) {
                                printer_type = pair.first;
                                break;
                            }
                        }
                        const std::string resolved_model = DevPrinterConfigUtil::resolve_printer_model_id(printer_type);
                        obj->printer_type             = resolved_model;
                        obj->printer_model_advertised = !resolved_model.empty();
                        obj->reported_printer_model   = printer_type;
                    } else if (provider == ORCA_CLOUD_PROVIDER) {
                        // OrcaCloud lists the model its owner set, so a printer listed without one has none.
                        // In another cloud's list a missing model says nothing about the printer.
                        obj->printer_type.clear();
                        obj->printer_model_advertised = false;
                        obj->reported_printer_model.clear();
                    }
                    seed_agent_device_identity(m_agent, obj->printer_agent_id, *obj);
                    if (!elem["task_status"].is_null())
                        obj->iot_print_status = elem["task_status"].get<std::string>();
                    if (elem.contains("dev_product_name") && !elem["dev_product_name"].is_null())
                        obj->dev_product_name = elem["dev_product_name"].get<std::string>();
                    if (elem.contains("dev_access_code") && !elem["dev_access_code"].is_null())
                    {
                        std::string acc_code = elem["dev_access_code"].get<std::string>();
                        acc_code.erase(std::remove(acc_code.begin(), acc_code.end(), '\n'), acc_code.end());
                        obj->set_access_code(acc_code);
                    }

                    BOOST_LOG_TRIVIAL(trace) << "Orca diagnostic: parsed cloud machine dev_id=" << dev_id
                                            << " name=" << obj->get_dev_name()
                                            << " agent_id=" << obj->printer_agent_id
                                            << " connection_type=" << obj->connection_type()
                                            << " online=" << obj->m_is_online;
                }

                //remove MachineObject from userMachineList
                std::map<std::string, MachineObject*>::iterator iterat;
                for (iterat = userMachineList.begin(); iterat != userMachineList.end(); )
                {
                    if (new_list.find(iterat->first) == new_list.end())
                    {
                        iterat = userMachineList.erase(iterat);
                    }
                    else
                    {
                        iterat++;
                    }
                }
                BOOST_LOG_TRIVIAL(trace) << "Orca diagnostic: parse_user_print_info complete provider=" << provider
                                        << " parsed_count=" << new_list.size()
                                        << " stored_count=" << userMachineList.size();
            }
            return has_device_list;
        }
        catch (std::exception& e)
        {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << " exception=" << e.what();
        }
        return false;
    }

    void DeviceManager::update_user_machine_list_info(const std::string& provider)
    {
        if (!m_agent) return;

        BOOST_LOG_TRIVIAL(debug) << "update_user_machine_list_info";
        unsigned int http_code;
        std::string body;
        int result = m_agent->get_user_print_info(&http_code, &body, provider);
        BOOST_LOG_TRIVIAL(trace) << "Orca diagnostic: get_user_print_info provider=" << provider
                                << " result=" << result << " http_code=" << http_code
                                << " body_bytes=" << body.size();
        if (result == 0)
        {
            // parse_user_print_info and on_machine_alive (SSDP for discovery) both mutate the same userMachineList map.
            // on_machine_alive mutates the map on the UI thread, do the same for parse_user_print_info.
            BOOST_LOG_TRIVIAL(trace) << "Orca diagnostic: queueing parse_user_print_info on UI thread";
            Slic3r::GUI::wxGetApp().CallAfter([this, body]() {
                // The parse may restore a printer (restore_last_machine()), which needs a live app.
                if (!Slic3r::GUI::wxGetApp().is_closing())
                    parse_user_print_info(body);
            });
        }
    }

    // The remembered printer is kept per printer agent: each agent lists its own machines, so a
    // printer preset of another agent in between must not make Orca forget this agent's printer.
    void DeviceManager::record_user_last_machine(const std::string& dev_id)
    {
        AppConfig*        config   = get_app_config();
        const std::string agent_id = get_current_printer_agent_id();
        if (!config || agent_id.empty())
            return;

        // A forget leaves no entry, so the section lists only remembered printers.
        if (!dev_id.empty())
            config->set(LAST_SELECTED_MACHINE_SECTION, agent_id, dev_id);
        else
            config->erase(LAST_SELECTED_MACHINE_SECTION, agent_id);
        // The pre-per-agent key is only read until the Bambu agent records its own printer, a forget
        // included, so it can't bring back a printer the user has left.
        if (agent_id == BBL_PRINTER_AGENT_ID && config->has(LEGACY_LAST_SELECTED_MACHINE_KEY))
            config->erase("app", LEGACY_LAST_SELECTED_MACHINE_KEY);
    }

    // The connected printer, so startup can reconnect it whatever the preset names. One entry for now;
    // the list form leaves room for several printers.
    void DeviceManager::record_last_connected_printer(const std::string& dev_id)
    {
        AppConfig* config = get_app_config();
        if (!config || !cross_agent_selection())
            return;
        if (!dev_id.empty())
            config->set("app", LAST_CONNECTED_PRINTERS_KEY, dev_id);
        else
            config->erase("app", LAST_CONNECTED_PRINTERS_KEY);
    }

    void DeviceManager::on_printer_agents_setting_changed()
    {
        AppConfig* config = get_app_config();
        if (config && !cross_agent_selection())
            config->erase("app", LAST_CONNECTED_PRINTERS_KEY);
    }

    std::vector<std::string> DeviceManager::last_connected_printers() const
    {
        std::vector<std::string> dev_ids;
        if (const AppConfig* config = get_app_config())
            boost::split(dev_ids, config->get("app", LAST_CONNECTED_PRINTERS_KEY), boost::is_any_of(";"), boost::token_compress_on);
        dev_ids.erase(std::remove(dev_ids.begin(), dev_ids.end(), std::string()), dev_ids.end());
        return dev_ids;
    }

    bool DeviceManager::restore_last_connected_printer(const std::string& preset_agent_id)
    {
        if (!cross_agent_selection() || get_selected_machine())
            return false;

        // The owner comes from the printer's local record. A printer of the preset's own agent, one that
        // names no agent included, is left to the preset's selection, which reconnects it as it does with
        // the setting off.
        for (const std::string& dev_id : last_connected_printers()) {
            const auto it = localMachineList.find(dev_id);
            if (it == localMachineList.end() || !it->second)
                continue;
            const std::string& owner = it->second->printer_agent_id;
            if (owner.empty() || owner == preset_agent_id)
                continue;
            if (set_selected_machine(dev_id)) {
                m_restoring_printer = dev_id;
                m_restore_started   = std::chrono::steady_clock::now();
                return true;
            }
        }
        return false;
    }

    std::string DeviceManager::get_user_last_machine() const
    {
        const std::string agent_id = get_current_printer_agent_id();
        if (AppConfig* config = get_app_config(); config && !agent_id.empty()) {
            const std::string last_machine = config->get(LAST_SELECTED_MACHINE_SECTION, agent_id);
            if (!last_machine.empty())
                return last_machine;
            // The legacy key holds whichever agent's printer was selected last. Only Bambu printers
            // are restored from it: the other agents select the preset's print_host.
            if (agent_id == BBL_PRINTER_AGENT_ID) {
                const std::string legacy_machine = config->get(LEGACY_LAST_SELECTED_MACHINE_KEY);
                if (!legacy_machine.empty())
                    return legacy_machine;
            }
        }

        return m_agent ? m_agent->get_user_selected_machine() : "";
    }

    void DeviceManager::load_last_machine()
    {
        // Reconnect only the printer the user last selected under this agent, LAN or cloud, never
        // another one: an unrequested connection to a printer the user then switches away from is
        // torn down mid-flight, which the 02.08 network plugin does not survive.
        if (get_selected_machine())
            return;

        const std::string last_machine = get_user_last_machine();
        if (!last_machine.empty() && get_my_machine_list(get_current_printer_agent_id()).count(last_machine) != 0)
            set_selected_machine(last_machine);
    }

    void DeviceManager::restore_last_machine()
    {
        // A cloud printer is listed only once the account's machine list arrives, so until a list is
        // accepted (parse_user_print_info) or a selection is made, the restore stays pending.
        m_restore_last_machine = true;
        load_last_machine();
    }

    void DeviceManager::OnMachineBindStateChanged(MachineObject* obj, const std::string& new_state)
    {
        if (!obj) { return; }
        if (obj->get_dev_id() == selected_machine)
        {
            if (new_state == "free") { OnSelectedMachineLost(); }
        }
    }

    void DeviceManager::OnSelectedMachineLost()
    {
        GUI::wxGetApp().sidebar().update_sync_status(nullptr);
        GUI::wxGetApp().sidebar().load_ams_list(nullptr);
    }

    void DeviceManager::OnSelectedMachineChanged(const std::string& /*pre_dev_id*/,
                                                 const std::string& new_dev_id)
    {
        // A selection change outside set_selected_machine(), such as signing out, ends the wait too.
        if (new_dev_id != m_restoring_printer)
            m_restoring_printer.clear();
        {
            LifecycleEventContext ctx;
            ctx.name = new_dev_id; // empty string is a valid deselection
            ctx.code = LifecycleEvtCode::Ok;
            fire_lifecycle_event(LifecycleEvent::DeviceSelected, ctx);
        }
        if (MachineObject* obj_ = get_selected_machine()) {
            GUI::wxGetApp().sidebar().update_sync_status(obj_);
            if(m_agent->get_filament_sync_mode() == FilamentSyncMode::subscription)
            {
                GUI::wxGetApp().sidebar().load_ams_list(obj_);
            }
        };
    }

    void DeviceManager::reload_printer_settings()
    {
        for (auto obj : this->userMachineList) { obj.second->reload_printer_settings(); };
    }


    DeviceManagerRefresher::DeviceManagerRefresher(DeviceManager* manger) : wxObject()
    {
        m_manager = manger;
        m_timer = new wxTimer();
        m_timer->Bind(wxEVT_TIMER, &DeviceManagerRefresher::on_timer, this);
    }

    DeviceManagerRefresher::~DeviceManagerRefresher()
    {
        m_timer->Stop();
        delete m_timer;
    }

    void DeviceManagerRefresher::on_timer(wxTimerEvent& event)
    {
        if (!m_manager) { return; }

        NetworkAgent* agent = m_manager->get_agent();
        if (!agent) { return; }

        // reset to active
        Slic3r::GUI::wxGetApp().reset_to_active();

        MachineObject* obj = m_manager->get_selected_machine();
        if (!obj) { return; }

        // check valid machine
        if (obj && m_manager->get_my_machine(obj->get_dev_id()) == nullptr)
        {
            // The deselect ends the restore, so ask first.
            const bool restore_failed = m_manager->is_restoring_printer(obj->get_dev_id());
            m_manager->set_selected_machine("");
            agent->set_user_selected_machine("");
            if (restore_failed)
                Slic3r::GUI::wxGetApp().fall_back_to_preset_printer();
            return;
        }

        // The printer startup reconnected never connected: give it up for the preset's own selection. One
        // whose status has arrived is connected even when its agent reports no connect, as a plugin may not.
        if (obj->m_push_count > 0 && m_manager->is_restoring_printer(obj->get_dev_id()))
            m_manager->clear_restoring_printer();
        if (m_manager->restore_timed_out(std::chrono::steady_clock::now())) {
            BOOST_LOG_TRIVIAL(info) << "DeviceManagerRefresher::on_timer the reconnected printer " << obj->get_dev_id()
                                    << " did not connect, select the preset's printer";
            m_manager->set_selected_machine("");
            Slic3r::GUI::wxGetApp().fall_back_to_preset_printer();
            return;
        }

        // do some refresh
        const auto cloud_provider = Slic3r::GUI::wxGetApp().get_printer_cloud_provider();
        if (Slic3r::GUI::wxGetApp().is_user_login(cloud_provider))
        {
            try {
                m_manager->check_pushing();
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(error) << "DeviceManagerRefresher::on_timer check_pushing exception="
                                         << e.what();
            } catch (...) {
                BOOST_LOG_TRIVIAL(error) << "DeviceManagerRefresher::on_timer check_pushing unknown exception";
            }

            try {
                agent->refresh_connection(cloud_provider);
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(error) << "DeviceManagerRefresher::on_timer refresh_connection exception="
                                         << e.what();
            } catch (...) {
                BOOST_LOG_TRIVIAL(error) << "DeviceManagerRefresher::on_timer refresh_connection unknown exception";
            }
        }

        // certificate
        try {
            agent->install_device_cert(obj->get_dev_id(), obj->is_lan_mode_printer());
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(error) << "DeviceManagerRefresher::on_timer install_device_cert exception="
                                     << e.what();
        } catch (...) {
            BOOST_LOG_TRIVIAL(error) << "DeviceManagerRefresher::on_timer install_device_cert unknown exception";
        }
    }
}
