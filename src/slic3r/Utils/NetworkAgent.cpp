#include "NetworkAgent.hpp"

#include <cstddef>
#include <map>
#include <set>
#include <memory>
#include <cstdint>
#include <exception>
#include <functional>
#include "IPrinterFileOperations.hpp"
#include "IPrinterUploadSession.hpp"
#include "PrinterAgentErrors.hpp"
#include "PrinterTransport.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/ProjectTask.hpp"
#include <stdlib.h>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>
#include <utility>
#include "CloudProvider.hpp"
#include "ICloudServiceAgent.hpp"
#include "IPrinterAgent.hpp"
#include "BBLNetworkPlugin.hpp"
#include "bambu_networking.hpp"

namespace Slic3r {

namespace {

template<typename Fn>
int invoke_on_all_cloud_agents(const std::map<std::string, std::shared_ptr<ICloudServiceAgent>>& cloud_agents, Fn&& fn)
{
    if (cloud_agents.empty()) {
        return -1;
    }

    int result = 0;
    for (const auto& cloud_agent_pair : cloud_agents) {
        const int ret = fn(*cloud_agent_pair.second);
        if (result == 0 && ret != 0) {
            result = ret;
        }
    }

    return result;
}

} // namespace

// ============================================================================
// Static methods - delegate to BBLNetworkPlugin
// ============================================================================

std::string NetworkAgent::get_libpath_in_current_directory(std::string library_name)
{
    return BBLNetworkPlugin::get_libpath_in_current_directory(library_name);
}

std::string NetworkAgent::get_versioned_library_path(const std::string& version)
{
    return BBLNetworkPlugin::get_versioned_library_path(version);
}

bool NetworkAgent::versioned_library_exists(const std::string& version) { return BBLNetworkPlugin::versioned_library_exists(version); }

bool NetworkAgent::legacy_library_exists() { return BBLNetworkPlugin::legacy_library_exists(); }

void NetworkAgent::remove_legacy_library() { BBLNetworkPlugin::remove_legacy_library(); }

std::vector<std::string> NetworkAgent::scan_plugin_versions() { return BBLNetworkPlugin::scan_plugin_versions(); }

int NetworkAgent::initialize_network_module(bool using_backup, const std::string& version)
{
    return BBLNetworkPlugin::instance().initialize(using_backup, version);
}

int NetworkAgent::unload_network_module() { return BBLNetworkPlugin::instance().unload(); }

bool NetworkAgent::is_network_module_loaded() { return BBLNetworkPlugin::instance().is_loaded(); }

#if defined(_MSC_VER) || defined(_WIN32)
HMODULE NetworkAgent::get_bambu_source_entry() { return BBLNetworkPlugin::instance().get_bambu_source_entry(); }
#else
void* NetworkAgent::get_bambu_source_entry() { return BBLNetworkPlugin::instance().get_bambu_source_entry(); }
#endif

std::string NetworkAgent::get_version() { return BBLNetworkPlugin::instance().get_version(); }

void* NetworkAgent::get_network_function(const char* name) { return BBLNetworkPlugin::instance().get_network_function(name); }

NetworkLibraryLoadError NetworkAgent::get_load_error() { return BBLNetworkPlugin::instance().get_load_error(); }

void NetworkAgent::clear_load_error() { BBLNetworkPlugin::instance().clear_load_error(); }

void NetworkAgent::set_load_error(const std::string& message, const std::string& technical_details, const std::string& attempted_path)
{
    BBLNetworkPlugin::instance().set_load_error(message, technical_details, attempted_path);
}

// ============================================================================
// Constructors
// ============================================================================

NetworkAgent::NetworkAgent(std::shared_ptr<ICloudServiceAgent> cloud_agent, std::shared_ptr<IPrinterAgent> printer_agent)
    : m_printer_agent(std::move(printer_agent))
{
    if (m_printer_agent)
        m_printer_agent_id = m_printer_agent->get_agent_info().id;
    if (!cloud_agent) {
        BOOST_LOG_TRIVIAL(warning) << "Null cloud agent provided, skipping agent initialization";
        return;
    }
    if (cloud_agent->get_id().empty()) {
        BOOST_LOG_TRIVIAL(warning) << "Invalid cloud agent with empty ID provided, skipping agent initialization";
        return;
    }
    m_cloud_agents.emplace(cloud_agent->get_id(), std::move(cloud_agent));
}

NetworkAgent::~NetworkAgent()
{
    // Note: We don't destroy the agent here anymore since it's managed by BBLNetworkPlugin singleton
    // The singleton manages the agent lifecycle
}

void NetworkAgent::add_cloud_agent(const std::string& provider, std::shared_ptr<ICloudServiceAgent> agent)
{
    if (agent) {
        m_cloud_agents[provider] = std::move(agent);
    }
}

void NetworkAgent::set_printer_agent(std::shared_ptr<IPrinterAgent> printer_agent)
{
    m_user_machine_list_generation.fetch_add(1);
    auto old_printer_agent = m_printer_agent;

    m_printer_agent    = std::move(printer_agent);
    m_printer_agent_id = m_printer_agent ? m_printer_agent->get_agent_info().id : "";

    // Disconnect the old agent's connections/threads.
    if (old_printer_agent && old_printer_agent != m_printer_agent) {
        old_printer_agent->disconnect_printer();
        apply_printer_callbacks(old_printer_agent, {});
    }

    if (!m_printer_agent)
        return;

    apply_printer_callbacks(m_printer_agent, m_printer_callbacks);
}

std::shared_ptr<IPrinterAgent> NetworkAgent::agent_for(const std::string& agent_id) const
{
    if (agent_id.empty())
        return nullptr;
    if (m_printer_agent && m_printer_agent_id == agent_id)
        return m_printer_agent;
    return m_printer_agent_resolver ? m_printer_agent_resolver(agent_id) : nullptr;
}

bool NetworkAgent::make_agent_live(const std::string& agent_id)
{
    if (!agent_id.empty() && m_printer_agent && m_printer_agent_id == agent_id)
        return true;
    auto agent = agent_for(agent_id);
    if (!agent)
        return false;
    set_printer_agent(std::move(agent));
    notify_printer_agent_changed();
    return true;
}

void NetworkAgent::notify_printer_agent_changed()
{
    if (m_on_printer_agent_changed)
        m_on_printer_agent_changed();
}

void* NetworkAgent::get_network_agent() { return BBLNetworkPlugin::instance().get_agent(); }

void NetworkAgent::apply_printer_callbacks(const std::shared_ptr<IPrinterAgent>& printer_agent, const PrinterCallbacks& callbacks)
{
    if (!printer_agent) {
        return;
    }

    printer_agent->set_on_printer_connected_fn(callbacks.on_printer_connected_fn);
    printer_agent->set_on_subscribe_failure_fn(callbacks.on_subscribe_failure_fn);
    printer_agent->set_on_message_fn(callbacks.on_message_fn);
    printer_agent->set_on_user_message_fn(callbacks.on_user_message_fn);
    printer_agent->set_on_local_connect_fn(callbacks.on_local_connect_fn);
    printer_agent->set_on_local_message_fn(callbacks.on_local_message_fn);
    printer_agent->set_on_relay_error_fn(callbacks.on_relay_error_fn);
    printer_agent->set_queue_on_main_fn(callbacks.queue_on_main_fn);
    printer_agent->set_server_callback(callbacks.on_server_err_fn);
}

void NetworkAgent::apply_discovery_callback(const std::string& agent_id, DiscoveryEntry& entry)
{
    entry.session = std::make_shared<int>(0);
    if (!m_discovery_fn) {
        entry.agent->set_on_ssdp_msg_fn(nullptr);
        return;
    }

    entry.agent->set_on_ssdp_msg_fn([session = std::weak_ptr<int>(entry.session), agent_id, fn = m_discovery_fn,
                                     queue = m_printer_callbacks.queue_on_main_fn](std::string payload) {
        // Without a UI queue this would run on the agent's thread, so drop it.
        if (session.expired() || !queue)
            return;
        queue([session, agent_id, fn, payload = std::move(payload)]() mutable {
            // The agent may have been stopped while this event waited on the UI queue.
            if (!session.expired())
                fn(agent_id, std::move(payload));
        });
    });
}

void NetworkAgent::stop_discovery_entry(DiscoveryEntry& entry)
{
    // Expire the session first so nothing the agent emits while stopping is delivered.
    entry.session.reset();
    entry.agent->start_discovery(false, false);
    entry.agent->set_on_ssdp_msg_fn(nullptr);
}

int NetworkAgent::set_on_discovery_fn(DiscoveryFn fn)
{
    m_discovery_fn = std::move(fn);
    for (auto& [agent_id, entry] : m_discovery)
        apply_discovery_callback(agent_id, entry);
    return m_discovery.empty() ? -1 : 0;
}

void NetworkAgent::sync_discovery(const std::vector<std::shared_ptr<IPrinterAgent>>& candidates,
                                  const std::set<std::string>&                       disabled_agent_ids,
                                  bool                                               every_agent,
                                  bool                                               live_scan)
{
    std::map<std::string, std::shared_ptr<IPrinterAgent>> wanted;
    const auto consider = [&](const std::shared_ptr<IPrinterAgent>& agent) {
        if (!agent)
            return;
        const std::string agent_id = agent->get_agent_info().id;
        if (agent_id.empty())
            return;
        const bool requested = m_live_discovery_requested && agent == m_printer_agent;
        bool       wanted_agent;
        if (!every_agent) {
            // A scan the picker started keeps running after it closes, also while another agent is live.
            const auto left = m_left_running.find(agent_id);
            const bool left_running = left != m_left_running.end() && left->second.lock() == agent;
            wanted_agent = agent == m_printer_agent && (live_scan || requested || is_discovering(agent_id) || left_running);
        }
        else
            // The switch only turns off scans: the live agent still reports its configured host.
            wanted_agent = agent->discovers_on_lan() ? requested || disabled_agent_ids.count(agent_id) == 0 : agent == m_printer_agent;
        if (wanted_agent)
            wanted.emplace(agent_id, agent);
    };
    if (every_agent)
        for (const auto& agent : candidates)
            consider(agent);
    consider(m_printer_agent);

    for (auto it = m_discovery.begin(); it != m_discovery.end();) {
        const auto found = wanted.find(it->first);
        if (found != wanted.end() && found->second == it->second.agent) {
            it->second.live_only = !every_agent;
            ++it;
            continue;
        }
        if (!every_agent && it->second.live_only) {
            // Only its events stop: stopping a scan can wait on the agent's thread.
            it->second.session.reset();
            it->second.agent->set_on_ssdp_msg_fn(nullptr);
            m_left_running[it->first] = it->second.agent;
        } else {
            stop_discovery_entry(it->second);
        }
        it = m_discovery.erase(it);
    }

    for (const auto& [agent_id, agent] : wanted) {
        if (m_discovery.count(agent_id) != 0)
            continue;
        DiscoveryEntry& entry = m_discovery[agent_id];
        entry.agent           = agent;
        entry.live_only       = !every_agent;
        if (const auto left = m_left_running.find(agent_id); left != m_left_running.end()) {
            if (left->second.lock() != agent)
                stop_left_running(left->second);
            m_left_running.erase(left);
        }
        apply_discovery_callback(agent_id, entry);
        agent->start_discovery(true, false);
    }

    // With printer agents on, a scan left running is either live again above or not wanted at all.
    if (every_agent) {
        for (const auto& [agent_id, agent] : m_left_running)
            stop_left_running(agent);
        m_left_running.clear();
    }
}

void NetworkAgent::stop_all_discovery(const std::string& except_agent_id)
{
    for (auto it = m_discovery.begin(); it != m_discovery.end();) {
        if (it->first == except_agent_id) {
            ++it;
            continue;
        }
        stop_discovery_entry(it->second);
        it = m_discovery.erase(it);
    }
    for (auto it = m_left_running.begin(); it != m_left_running.end();) {
        if (it->first == except_agent_id) {
            ++it;
            continue;
        }
        stop_left_running(it->second);
        it = m_left_running.erase(it);
    }
}

void NetworkAgent::stop_discovery(const std::string& agent_id)
{
    if (const auto left = m_left_running.find(agent_id); left != m_left_running.end()) {
        stop_left_running(left->second);
        m_left_running.erase(left);
    }
    const auto it = m_discovery.find(agent_id);
    if (it == m_discovery.end())
        return;
    stop_discovery_entry(it->second);
    m_discovery.erase(it);
}

void NetworkAgent::stop_left_running(const std::weak_ptr<IPrinterAgent>& agent)
{
    if (const auto left = agent.lock())
        left->start_discovery(false, false);
}

bool NetworkAgent::is_discovering(const std::string& agent_id) const { return m_discovery.count(agent_id) != 0; }

std::shared_ptr<ICloudServiceAgent> NetworkAgent::get_cloud_agent(const std::string& provider) const
{
    const auto& key = (provider.empty() || provider == ORCA_CLOUD_PROVIDER) ? ORCA_CLOUD_PROVIDER : provider;
    auto it = m_cloud_agents.find(key);
    return it != m_cloud_agents.end() ? it->second : nullptr;
}

// ============================================================================
// Shared agent methods
// ============================================================================

int NetworkAgent::set_queue_on_main_fn(QueueOnMainFn fn, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    m_printer_callbacks.queue_on_main_fn = fn;

    int ret = -1;
    if (cloud_agent)
        ret = cloud_agent->set_queue_on_main_fn(fn);
    if (m_printer_agent) {
        m_printer_agent->set_queue_on_main_fn(fn);
    }
    for (auto& [agent_id, entry] : m_discovery)
        apply_discovery_callback(agent_id, entry);
    return ret;
}

// ============================================================================
// Cloud agent methods
// ============================================================================

int NetworkAgent::init_log()
{
    return invoke_on_all_cloud_agents(m_cloud_agents, [](ICloudServiceAgent& cloud_agent) { return cloud_agent.init_log(); });
}

int NetworkAgent::set_config_dir(std::string config_dir)
{
    return invoke_on_all_cloud_agents(m_cloud_agents,
                                      [&config_dir](ICloudServiceAgent& cloud_agent) { return cloud_agent.set_config_dir(config_dir); });
}

int NetworkAgent::set_cert_file(std::string folder, std::string filename)
{
    return invoke_on_all_cloud_agents(m_cloud_agents, [&folder, &filename](ICloudServiceAgent& cloud_agent) {
        return cloud_agent.set_cert_file(folder, filename);
    });
}

int NetworkAgent::set_country_code(std::string country_code)
{
    return invoke_on_all_cloud_agents(m_cloud_agents, [&country_code](ICloudServiceAgent& cloud_agent) {
        return cloud_agent.set_country_code(country_code);
    });
}

int NetworkAgent::start()
{
    return invoke_on_all_cloud_agents(m_cloud_agents, [](ICloudServiceAgent& cloud_agent) { return cloud_agent.start(); });
}

int NetworkAgent::set_on_server_connected_fn(AppOnServerConnectedFn fn)
{
    return invoke_on_all_cloud_agents(m_cloud_agents,
                                      [fn](ICloudServiceAgent& cloud_agent) { return cloud_agent.set_on_server_connected_fn(fn); });
}

int NetworkAgent::set_on_http_error_fn(AppOnHttpErrorFn fn)
{
    return invoke_on_all_cloud_agents(m_cloud_agents,
                                      [fn](ICloudServiceAgent& cloud_agent) { return cloud_agent.set_on_http_error_fn(fn); });
}

int NetworkAgent::set_get_country_code_fn(GetCountryCodeFn fn)
{
    return invoke_on_all_cloud_agents(m_cloud_agents,
                                      [fn](ICloudServiceAgent& cloud_agent) { return cloud_agent.set_get_country_code_fn(fn); });
}

int NetworkAgent::change_user(std::string user_info, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->change_user(std::move(user_info));
    return -1;
}

bool NetworkAgent::is_user_login(const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->is_user_login();
    return false;
}

int NetworkAgent::user_logout(bool request, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->user_logout(request);
    return -1;
}

std::string NetworkAgent::get_user_id(const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_user_id();
    return "";
}

std::string NetworkAgent::get_user_name(const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_user_name();
    return "";
}

std::string NetworkAgent::get_user_avatar(const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_user_avatar();
    return "";
}

std::string NetworkAgent::get_user_nickname(const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_user_nickname();
    return "";
}

std::string NetworkAgent::build_login_cmd(const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->build_login_cmd();
    return "";
}

std::string NetworkAgent::build_logout_cmd(const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->build_logout_cmd();
    return "";
}

std::string NetworkAgent::build_login_info(const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->build_login_info();
    return "";
}

std::string NetworkAgent::get_cloud_service_host(const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_cloud_service_host();
    return "";
}

std::string NetworkAgent::get_cloud_login_url(const std::string& language, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_cloud_login_url(language);
    return "";
}

int NetworkAgent::connect_server()
{
    return invoke_on_all_cloud_agents(m_cloud_agents, [](ICloudServiceAgent& cloud_agent) { return cloud_agent.connect_server(); });
}

bool NetworkAgent::is_server_connected(const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->is_server_connected();
    return false;
}

int NetworkAgent::refresh_connection(const std::string& provider)
{
    if(provider.empty())
        return invoke_on_all_cloud_agents(m_cloud_agents, [](ICloudServiceAgent& cloud_agent) { return cloud_agent.refresh_connection(); });
    else {
        const auto cloud_agent = get_cloud_agent(provider);
        if (cloud_agent)
            return cloud_agent->refresh_connection();
        return -1;
    }
     
}

void NetworkAgent::enable_multi_machine(bool enable, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        cloud_agent->enable_multi_machine(enable);
}

int NetworkAgent::get_user_presets(std::map<std::string, std::map<std::string, std::string>>* user_presets, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_user_presets(user_presets);
    return -1;
}

std::string NetworkAgent::request_setting_id(std::string                         name,
                                             std::map<std::string, std::string>* values_map,
                                             unsigned int*                       http_code,
                                             const std::string&                  provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->request_setting_id(std::move(name), values_map, http_code);
    return "";
}

int NetworkAgent::put_setting(std::string                         setting_id,
                              std::string                         name,
                              std::map<std::string, std::string>* values_map,
                              unsigned int*                       http_code,
                              const std::string&                  provider,
                              bool force)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->put_setting(std::move(setting_id), std::move(name), values_map, http_code, force);
    return -1;
}

int NetworkAgent::get_setting_list(std::string bundle_version, ProgressFn pro_fn, WasCancelledFn cancel_fn, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_setting_list(std::move(bundle_version), pro_fn, cancel_fn);
    return -1;
}

int NetworkAgent::get_setting_list2(
    std::string bundle_version, CheckFn chk_fn, ProgressFn pro_fn, WasCancelledFn cancel_fn, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_setting_list2(std::move(bundle_version), chk_fn, pro_fn, cancel_fn);
    return -1;
}

int NetworkAgent::delete_setting(std::string setting_id, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->delete_setting(std::move(setting_id));
    return -1;
}

int NetworkAgent::get_my_message(int type, int after, int limit, unsigned int* http_code, std::string* http_body, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_my_message(type, after, limit, http_code, http_body);
    return -1;
}

int NetworkAgent::check_user_task_report(int* task_id, bool* printable, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->check_user_task_report(task_id, printable);
    return -1;
}

int NetworkAgent::get_user_print_info(unsigned int* http_code, std::string* http_body, const std::string& provider)
{
    const std::string request_agent_id = m_printer_agent_id;
    const std::uint64_t request_generation = m_user_machine_list_generation.fetch_add(1) + 1;
    const auto cloud_agent = get_cloud_agent(provider);
    if (!cloud_agent)
        return -1;

    const int result = cloud_agent->get_user_print_info(http_code, http_body);
    if (result == 0 && http_body) {
        try {
            nlohmann::json response = nlohmann::json::parse(*http_body);
            response["provider"] = provider;
            response["agent_id"] = request_agent_id;
            response["generation"] = request_generation;
            *http_body = response.dump();
        }
        catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << " metadata injection exception=" << e.what();
        }
    }
    return result;
}

int NetworkAgent::get_user_tasks(TaskQueryParams params, std::string* http_body, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_user_tasks(params, http_body);
    return -1;
}

int NetworkAgent::get_printer_firmware(std::string dev_id, unsigned* http_code, std::string* http_body, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_printer_firmware(std::move(dev_id), http_code, http_body);
    return -1;
}

int NetworkAgent::get_task_plate_index(std::string task_id, int* plate_index, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_task_plate_index(std::move(task_id), plate_index);
    return -1;
}

int NetworkAgent::get_user_info(int* identifier, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_user_info(identifier);
    return -1;
}

int NetworkAgent::get_subtask_info(
    std::string subtask_id, std::string* task_json, unsigned int* http_code, std::string* http_body, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_subtask_info(std::move(subtask_id), task_json, http_code, http_body);
    return -1;
}

int NetworkAgent::get_slice_info(
    std::string project_id, std::string profile_id, int plate_index, std::string* slice_json, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_slice_info(std::move(project_id), std::move(profile_id), plate_index, slice_json);
    return -1;
}

int NetworkAgent::query_bind_status(std::vector<std::string> query_list,
                                    unsigned int*            http_code,
                                    std::string*             http_body,
                                    const std::string&       provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->query_bind_status(std::move(query_list), http_code, http_body);
    return -1;
}

int NetworkAgent::modify_printer_name(std::string dev_id, std::string dev_name, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->modify_printer_name(std::move(dev_id), std::move(dev_name));
    return -1;
}

int NetworkAgent::get_camera_url(std::string dev_id, std::function<void(std::string)> callback, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_camera_url(std::move(dev_id), std::move(callback));
    return -1;
}

std::shared_ptr<CloudPrinterConnection> NetworkAgent::get_printer_connection(const std::string& dev_id, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    return cloud_agent ? cloud_agent->get_printer_connection(dev_id) : nullptr;
}

int NetworkAgent::get_design_staffpick(int offset, int limit, std::function<void(std::string)> callback, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_design_staffpick(offset, limit, std::move(callback));
    return -1;
}

int NetworkAgent::start_publish(
    PublishParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, std::string* out, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->start_publish(params, update_fn, cancel_fn, out);
    return -1;
}

int NetworkAgent::get_model_publish_url(std::string* url, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_model_publish_url(url);
    return -1;
}

int NetworkAgent::get_subtask(BBLModelTask* task, OnGetSubTaskFn getsub_fn, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_subtask(task, getsub_fn);
    return -1;
}

int NetworkAgent::get_model_mall_home_url(std::string* url, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_model_mall_home_url(url);
    return -1;
}

int NetworkAgent::get_model_mall_detail_url(std::string* url, std::string id, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_model_mall_detail_url(url, std::move(id));
    return -1;
}

int NetworkAgent::get_my_profile(std::string token, unsigned int* http_code, std::string* http_body, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_my_profile(std::move(token), http_code, http_body);
    return -1;
}

int NetworkAgent::get_my_token(std::string ticket, unsigned int* http_code, std::string* http_body, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_my_token(std::move(ticket), http_code, http_body);
    return -1;
}

int NetworkAgent::track_enable(bool enable)
{
    // Orca cloud has no telemetry; the only cloud agent that tracks events is BBL.
    this->enable_track = enable;
    const auto cloud_agent = get_cloud_agent(BBL_CLOUD_PROVIDER);
    if (cloud_agent)
        return cloud_agent->track_enable(enable);
    return 0;
}

int NetworkAgent::track_remove_files()
{
    const auto cloud_agent = get_cloud_agent(BBL_CLOUD_PROVIDER);
    if (cloud_agent)
        return cloud_agent->track_remove_files();
    return 0;
}

int NetworkAgent::track_event(std::string evt_key, std::string content, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->track_event(std::move(evt_key), std::move(content));
    return -1;
}

int NetworkAgent::track_header(std::string header, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->track_header(std::move(header));
    return -1;
}

int NetworkAgent::track_update_property(std::string name, std::string value, std::string type, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->track_update_property(std::move(name), std::move(value), std::move(type));
    return -1;
}

int NetworkAgent::track_get_property(std::string name, std::string& value, std::string type, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->track_get_property(std::move(name), value, std::move(type));
    return -1;
}

int NetworkAgent::put_model_mall_rating(int                      design_id,
                                        int                      score,
                                        std::string              content,
                                        std::vector<std::string> images,
                                        unsigned int&            http_code,
                                        std::string&             http_error,
                                        const std::string&       provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->put_model_mall_rating(design_id, score, std::move(content), std::move(images), http_code, http_error);
    return -1;
}

int NetworkAgent::get_oss_config(
    std::string& config, std::string country_code, unsigned int& http_code, std::string& http_error, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_oss_config(config, std::move(country_code), http_code, http_error);
    return -1;
}

int NetworkAgent::put_rating_picture_oss(std::string&       config,
                                         std::string&       pic_oss_path,
                                         std::string        model_id,
                                         int                profile_id,
                                         unsigned int&      http_code,
                                         std::string&       http_error,
                                         const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->put_rating_picture_oss(config, pic_oss_path, std::move(model_id), profile_id, http_code, http_error);
    return -1;
}

int NetworkAgent::get_model_mall_rating_result(
    int job_id, std::string& rating_result, unsigned int& http_code, std::string& http_error, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_model_mall_rating_result(job_id, rating_result, http_code, http_error);
    return -1;
}

int NetworkAgent::get_mw_user_preference(std::function<void(std::string)> callback, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_mw_user_preference(std::move(callback));
    return -1;
}

int NetworkAgent::get_mw_user_4ulist(int seed, int limit, std::function<void(std::string)> callback, const std::string& provider)
{
    const auto cloud_agent = get_cloud_agent(provider);
    if (cloud_agent)
        return cloud_agent->get_mw_user_4ulist(seed, limit, std::move(callback));
    return -1;
}

// ============================================================================
// Printer agent methods
// ============================================================================

int NetworkAgent::set_on_printer_connected_fn(OnPrinterConnectedFn fn)
{
    m_printer_callbacks.on_printer_connected_fn = fn;
    if (m_printer_agent)
        return m_printer_agent->set_on_printer_connected_fn(fn);
    return -1;
}

int NetworkAgent::set_on_subscribe_failure_fn(GetSubscribeFailureFn fn)
{
    m_printer_callbacks.on_subscribe_failure_fn = fn;
    if (m_printer_agent)
        return m_printer_agent->set_on_subscribe_failure_fn(fn);
    return -1;
}

int NetworkAgent::set_on_message_fn(OnMessageFn fn)
{
    m_printer_callbacks.on_message_fn = fn;
    if (m_printer_agent)
        return m_printer_agent->set_on_message_fn(fn);
    return -1;
}

int NetworkAgent::set_on_user_message_fn(OnMessageFn fn)
{
    m_printer_callbacks.on_user_message_fn = fn;
    if (m_printer_agent)
        return m_printer_agent->set_on_user_message_fn(fn);
    return -1;
}

int NetworkAgent::set_on_local_connect_fn(OnLocalConnectedFn fn)
{
    m_printer_callbacks.on_local_connect_fn = fn;
    if (m_printer_agent)
        return m_printer_agent->set_on_local_connect_fn(fn);
    return -1;
}

int NetworkAgent::set_on_local_message_fn(OnMessageFn fn)
{
    m_printer_callbacks.on_local_message_fn = fn;
    if (m_printer_agent)
        return m_printer_agent->set_on_local_message_fn(fn);
    return -1;
}

int NetworkAgent::set_on_relay_error_fn(OnRelayErrorFn fn)
{
    m_printer_callbacks.on_relay_error_fn = fn;
    if (m_printer_agent)
        return m_printer_agent->set_on_relay_error_fn(fn);
    return -1;
}

int NetworkAgent::set_server_callback(OnServerErrFn fn)
{
    m_printer_callbacks.on_server_err_fn = fn;
    if (m_printer_agent)
        return m_printer_agent->set_server_callback(fn);
    return -1;
}

int NetworkAgent::send_message(std::string dev_id, std::string json_str, int qos, int flag)
{
    if (m_printer_agent)
        return m_printer_agent->send_message(dev_id, json_str, qos, flag);
    return -1;
}

bool NetworkAgent::owns_agent(const std::string& expected_agent_id) const
{
    if (!m_printer_agent)
        return false;
    return expected_agent_id.empty() || m_printer_agent->get_agent_info().id == expected_agent_id;
}

bool NetworkAgent::supports_command(const std::string& expected_agent_id, const std::string& dev_id,
                                   const std::string& command) const
{
    if (!owns_agent(expected_agent_id))
        return false;
    return m_printer_agent->supports_command(dev_id, command);
}

bool NetworkAgent::supports_feature(const std::string& expected_agent_id, const std::string& dev_id,
                                   const std::string& feature) const
{
    if (!owns_agent(expected_agent_id))
        return false;
    return m_printer_agent->supports_feature(dev_id, feature);
}

std::string NetworkAgent::access_code(const std::string& expected_agent_id, const std::string& dev_id) const
{
    if (!owns_agent(expected_agent_id) || !m_printer_agent)
        return {};
    return m_printer_agent->access_code(dev_id);
}

void NetworkAgent::clear_access_code(const std::string& expected_agent_id, const std::string& dev_id)
{
    if (owns_agent(expected_agent_id) && m_printer_agent)
        m_printer_agent->clear_access_code(dev_id);
}

PrinterStorageActions NetworkAgent::storage_actions(const std::string& dev_id) const
{
    if (m_printer_agent)
        return m_printer_agent->storage_actions(dev_id);
    return {};
}

PrinterEndpointPlan NetworkAgent::plan_endpoint(const PrinterTransportContext& context, PrinterEndpointUse use)
{
    if (m_printer_agent)
        return m_printer_agent->plan_endpoint(context, use);
    return {};
}

std::shared_ptr<IPrinterUploadSession> NetworkAgent::create_upload_session(const PrinterTransportContext& context)
{
    if (m_printer_agent)
        return m_printer_agent->create_upload_session(context);
    return {};
}

std::function<bool()> NetworkAgent::make_internal_upload_probe(const PrinterTransportContext& context)
{
    if (m_printer_agent)
        return m_printer_agent->make_internal_upload_probe(context);
    return {};
}

bool NetworkAgent::uses_status_tunnel() const
{
    if (m_printer_agent)
        return m_printer_agent->uses_status_tunnel();
    return false;
}

bool NetworkAgent::set_device_identity(const std::string& expected_agent_id, const std::string& dev_id,
                                       const std::string& reported_model)
{
    if (!owns_agent(expected_agent_id) || !m_printer_agent)
        return false;
    m_printer_agent->set_device_identity(dev_id, reported_model);
    return true;
}

int NetworkAgent::command_ams_refresh_rfid(std::string dev_id, int ams_id, int slot_id, int sequence_id, bool lan_mode)
{
    if (m_printer_agent)
        return m_printer_agent->command_ams_refresh_rfid(dev_id, ams_id, slot_id, sequence_id, lan_mode);
    return -1;
}

int NetworkAgent::command_get_auto_nozzle_mapping(std::string dev_id, const nlohmann::json& request, int sequence_id, bool lan_mode)
{
    if (m_printer_agent)
        return m_printer_agent->command_get_auto_nozzle_mapping(dev_id, request, sequence_id, lan_mode);
    return -1;
}

int NetworkAgent::command_ams_switch_firmware(std::string dev_id, int firmware_idx, int sequence_id, bool lan_mode, nlohmann::json* out_request)
{
    if (m_printer_agent)
        return m_printer_agent->command_ams_switch_firmware(dev_id, firmware_idx, sequence_id, lan_mode, out_request);
    return -1;
}

int NetworkAgent::command_ack_proceed(std::string dev_id, const nlohmann::json& proceed, bool lan_mode)
{
    if (m_printer_agent)
        return m_printer_agent->command_ack_proceed(dev_id, proceed, lan_mode);
    return -1;
}

int NetworkAgent::command_dont_remind_next_time(std::string dev_id, const nlohmann::json& mqtt_guard_json, bool lan_mode)
{
    if (m_printer_agent)
        return m_printer_agent->command_dont_remind_next_time(dev_id, mqtt_guard_json, lan_mode);
    return -1;
}

bool NetworkAgent::supports_ams_slot_refresh() const
{
    if (m_printer_agent)
        return m_printer_agent->supports_ams_slot_refresh();
    return true;
}

int NetworkAgent::command_ams_calibrate(std::string dev_id, int ams_id, int sequence_id, bool lan_mode)
{
    if (m_printer_agent)
        return m_printer_agent->command_ams_calibrate(dev_id, ams_id, sequence_id, lan_mode);
    return -1;
}

int NetworkAgent::command_ams_select_tray(std::string dev_id, std::string tray_id, int sequence_id, bool lan_mode)
{
    if (m_printer_agent)
        return m_printer_agent->command_ams_select_tray(dev_id, tray_id, sequence_id, lan_mode);
    return -1;
}

int NetworkAgent::command_start_camera(std::string dev_id)
{
    if (m_printer_agent)
        return m_printer_agent->command_start_camera(dev_id);
    return -1;
}

int NetworkAgent::command_xyz_abs(std::string dev_id, int sequence_id, bool lan_mode)
{
    if (m_printer_agent)
        return m_printer_agent->command_xyz_abs(dev_id, sequence_id, lan_mode);
    return -1;
}

int NetworkAgent::command_auto_leveling(std::string dev_id, int sequence_id, bool lan_mode)
{
    if (m_printer_agent)
        return m_printer_agent->command_auto_leveling(dev_id, sequence_id, lan_mode);
    return -1;
}

int NetworkAgent::command_go_home(std::string dev_id, bool is_printing, bool supports_mqtt_homing, int sequence_id, bool lan_mode)
{
    if (m_printer_agent)
        return m_printer_agent->command_go_home(dev_id, is_printing, supports_mqtt_homing, sequence_id, lan_mode);
    return -1;
}

int NetworkAgent::command_set_bed(std::string dev_id, int temp, bool supports_mqtt_bed_ctrl, int sequence_id, bool lan_mode)
{
    if (m_printer_agent)
        return m_printer_agent->command_set_bed(dev_id, temp, supports_mqtt_bed_ctrl, sequence_id, lan_mode);
    return -1;
}

int NetworkAgent::command_set_nozzle(std::string dev_id, int temp, int sequence_id, bool lan_mode)
{
    if (m_printer_agent)
        return m_printer_agent->command_set_nozzle(dev_id, temp, sequence_id, lan_mode);
    return -1;
}

int NetworkAgent::command_axis_control(std::string dev_id, std::string axis, double unit, double input_val, int speed,
                                        bool is_core_xy, bool supports_mqtt_axis_control, int sequence_id, bool lan_mode)
{
    if (m_printer_agent)
        return m_printer_agent->command_axis_control(dev_id, axis, unit, input_val, speed, is_core_xy, supports_mqtt_axis_control, sequence_id, lan_mode);
    return -1;
}

int NetworkAgent::connect_printer(const PrinterConnectionParams& params)
{
    if (m_printer_agent)
        return m_printer_agent->connect_printer(params);
    return -1;
}

int NetworkAgent::disconnect_printer()
{
    if (m_printer_agent)
        return m_printer_agent->disconnect_printer();
    return -1;
}

int NetworkAgent::send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag)
{
    if (m_printer_agent)
        return m_printer_agent->send_message_to_printer(dev_id, json_str, qos, flag);
    return -1;
}

std::string NetworkAgent::default_lan_username() const
{
    if (m_printer_agent)
        return m_printer_agent->default_lan_username();
    return {};
}

int NetworkAgent::check_cert()
{
    if (m_printer_agent)
        return m_printer_agent->check_cert();
    return -1;
}

void NetworkAgent::install_device_cert(std::string dev_id, bool lan_only)
{
    if (m_printer_agent)
        m_printer_agent->install_device_cert(dev_id, lan_only);
}

bool NetworkAgent::start_discovery(bool start, bool sending)
{
    if (m_printer_agent)
        return m_printer_agent->start_discovery(start, sending);
    return false;
}

int NetworkAgent::ping_bind(std::string ping_code)
{
    if (m_printer_agent)
        return m_printer_agent->ping_bind(ping_code);
    return -1;
}

int NetworkAgent::bind_detect(std::string dev_ip, std::string sec_link, detectResult& detect)
{
    if (m_printer_agent)
        return m_printer_agent->bind_detect(dev_ip, sec_link, detect);
    return -1;
}

int NetworkAgent::bind(
    std::string dev_ip, std::string dev_id, std::string dev_model, std::string sec_link, std::string timezone, bool improved, OnUpdateStatusFn update_fn)
{
    if (m_printer_agent)
        return m_printer_agent->bind(dev_ip, dev_id, dev_model, sec_link, timezone, improved, update_fn);
    return -1;
}

int NetworkAgent::unbind(std::string dev_id)
{
    if (m_printer_agent)
        return m_printer_agent->unbind(dev_id);
    return -1;
}

std::string NetworkAgent::get_user_selected_machine()
{
    if (m_printer_agent)
        return m_printer_agent->get_user_selected_machine();
    return "";
}

int NetworkAgent::set_user_selected_machine(std::string dev_id)
{
    BOOST_LOG_TRIVIAL(trace) << "NetworkAgent::set_user_selected_machine: dev_id=" << dev_id
                            << " printer_agent=" << (m_printer_agent ? m_printer_agent->get_agent_info().id : "<null>");
    if (m_printer_agent) {
        const int result = m_printer_agent->set_user_selected_machine(dev_id);
        BOOST_LOG_TRIVIAL(trace) << "NetworkAgent::set_user_selected_machine: result=" << result;
        return result;
    }
    BOOST_LOG_TRIVIAL(warning) << "NetworkAgent::set_user_selected_machine: no printer agent";
    return -1;
}

int NetworkAgent::start_subscribe(std::string module)
{
    if (m_printer_agent)
        return m_printer_agent->start_subscribe(std::move(module));
    return -1;
}

int NetworkAgent::stop_subscribe(std::string module)
{
    if (m_printer_agent)
        return m_printer_agent->stop_subscribe(std::move(module));
    return -1;
}

int NetworkAgent::add_subscribe(std::vector<std::string> dev_list)
{
    BOOST_LOG_TRIVIAL(trace) << "NetworkAgent::add_subscribe: count=" << dev_list.size()
                            << " printer_agent=" << (m_printer_agent ? m_printer_agent->get_agent_info().id : "<null>");
    if (m_printer_agent) {
        const int result = m_printer_agent->add_subscribe(std::move(dev_list));
        BOOST_LOG_TRIVIAL(trace) << "NetworkAgent::add_subscribe: result=" << result;
        return result;
    }
    BOOST_LOG_TRIVIAL(warning) << "NetworkAgent::add_subscribe: no printer agent";
    return -1;
}

int NetworkAgent::del_subscribe(std::vector<std::string> dev_list)
{
    BOOST_LOG_TRIVIAL(trace) << "NetworkAgent::del_subscribe: count=" << dev_list.size()
                            << " printer_agent=" << (m_printer_agent ? m_printer_agent->get_agent_info().id : "<null>");
    if (m_printer_agent) {
        const int result = m_printer_agent->del_subscribe(std::move(dev_list));
        BOOST_LOG_TRIVIAL(trace) << "NetworkAgent::del_subscribe: result=" << result;
        return result;
    }
    BOOST_LOG_TRIVIAL(warning) << "NetworkAgent::del_subscribe: no printer agent";
    return -1;
}

int NetworkAgent::start_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn)
{
    if (m_printer_agent)
        return m_printer_agent->start_print(params, update_fn, cancel_fn, wait_fn);
    return -1;
}

int NetworkAgent::start_local_print_with_record(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn)
{
    if (m_printer_agent)
        return m_printer_agent->start_local_print_with_record(params, update_fn, cancel_fn, wait_fn);
    return -1;
}

int NetworkAgent::start_send_gcode_to_sdcard(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn)
{
    if (m_printer_agent)
        return m_printer_agent->start_send_gcode_to_sdcard(params, update_fn, cancel_fn, wait_fn);
    return -1;
}

std::string NetworkAgent::stored_file_name(const PrintParams& params) const
{
    return m_printer_agent ? m_printer_agent->stored_file_name(params) : params.project_name;
}

int NetworkAgent::start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    if (m_printer_agent)
        return m_printer_agent->start_local_print(params, update_fn, cancel_fn);
    return -1;
}

int NetworkAgent::start_sdcard_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    if (m_printer_agent)
        return m_printer_agent->start_sdcard_print(params, update_fn, cancel_fn);
    return -1;
}

FilamentSyncMode NetworkAgent::get_filament_sync_mode() const
{
    if (m_printer_agent)
        return m_printer_agent->get_filament_sync_mode();
    return FilamentSyncMode::none;
}

bool NetworkAgent::requires_upload_check() const
{
    if (m_printer_agent)
        return m_printer_agent->requires_upload_check();
    return true;
}

bool NetworkAgent::needs_status_pull_before_ready() const
{
    if (m_printer_agent)
        return m_printer_agent->needs_status_pull_before_ready();
    return false;
}

bool NetworkAgent::fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode)
{
    if (m_printer_agent) {
        return m_printer_agent->fetch_filament_info(dev_id, sync_mode);
    }
    return false;
}

std::vector<MachineTopology::MaterialUnit> NetworkAgent::material_units() const
{
    if (m_printer_agent)
        return m_printer_agent->material_units();
    return {};
}

std::string NetworkAgent::to_orca_filament_id(const std::string& printer_filament_id) const
{
    if (m_printer_agent)
        return m_printer_agent->to_orca_filament_id(printer_filament_id);
    return printer_filament_id;
}

std::string NetworkAgent::from_orca_filament_id(const std::string& orca_filament_id) const
{
    if (m_printer_agent)
        return m_printer_agent->from_orca_filament_id(orca_filament_id);
    return orca_filament_id;
}

CameraStreamMode NetworkAgent::get_camera_stream_mode() const
{
    if (m_printer_agent)
        return m_printer_agent->get_camera_stream_mode();
    return CameraStreamMode::none;
}

bool NetworkAgent::get_camera_orientation(bool& flip_horizontal, bool& flip_vertical, int& rotation) const
{
    if (m_printer_agent)
        return m_printer_agent->get_camera_orientation(flip_horizontal, flip_vertical, rotation);
    return false;
}

std::string NetworkAgent::get_local_camera_stream_url() const
{
    if (m_printer_agent)
        return m_printer_agent->get_camera_url();
    return {};
}

bool NetworkAgent::owns_virtual_camera_stream(const std::string& dev_id, const std::string& service_url) const
{
    if (m_printer_agent)
        return m_printer_agent->owns_virtual_camera_stream(dev_id, service_url);
    return false;
}

std::vector<CameraInfo> NetworkAgent::get_cameras() const
{
    if (m_printer_agent)
        return m_printer_agent->get_cameras();
    return {};
}

int NetworkAgent::get_selected_camera_index() const
{
    if (m_printer_agent)
        return m_printer_agent->get_selected_camera_index();
    return 0;
}

bool NetworkAgent::select_camera(int index)
{
    if (m_printer_agent)
        return m_printer_agent->select_camera(index);
    return false;
}

int NetworkAgent::request_bind_ticket(std::string* ticket)
{
    if (m_printer_agent)
        return m_printer_agent->request_bind_ticket(ticket);
    return -1;
}

int NetworkAgent::get_hms_snapshot(std::string dev_id, std::string file_name, std::function<void(std::string, int)> callback)
{
    if (m_printer_agent)
        return m_printer_agent->get_hms_snapshot(dev_id, file_name, callback);
    return -1;
}

PrinterFileCapabilities NetworkAgent::file_capabilities(const std::string& dev_id) const
{
    if (m_printer_agent)
        return m_printer_agent->file_capabilities(dev_id);
    return {};
}

PrinterFileConnectionInfo NetworkAgent::printer_file_connection_info(const std::string& dev_id) const
{
    if (m_printer_agent)
        return m_printer_agent->printer_file_connection_info(dev_id);
    return {};
}

void NetworkAgent::prepare_printer_file_connection(const std::string& dev_id, bool enabled,
                                                   PrinterFileConnectionInfoFn done,
                                                   PrinterFileConnectionErrorFn on_failure)
{
    if (m_printer_agent) {
        m_printer_agent->prepare_printer_file_connection(dev_id, enabled, std::move(done), std::move(on_failure));
        return;
    }
    if (done)
        done(PrinterFileConnectionInfo{});
}

PrinterFileRetry NetworkAgent::retry_printer_file_connection(const std::string& dev_id)
{
    if (m_printer_agent)
        return m_printer_agent->retry_printer_file_connection(dev_id);
    return PrinterFileRetry::NotHandled;
}

void NetworkAgent::reset_printer_file_connection(const std::string& dev_id)
{
    if (m_printer_agent)
        m_printer_agent->reset_printer_file_connection(dev_id);
}

int NetworkAgent::list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::size_t offset,
                                     PrinterFileListFn callback)
{
    if (m_printer_agent)
        return m_printer_agent->list_printer_files(dev_id, root, path, offset, callback);
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int NetworkAgent::list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& storage,
                                     const std::string& path, std::size_t offset, PrinterFileListFn callback)
{
    if (m_printer_agent)
        return m_printer_agent->list_printer_files(dev_id, root, storage, path, offset, std::move(callback));
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int NetworkAgent::get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                             PrinterFileThumbnailFn callback)
{
    if (m_printer_agent)
        return m_printer_agent->get_printer_file_thumbnail(dev_id, root, path, callback);
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int NetworkAgent::get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const PrinterFileIdentifier& file,
                                             const std::string& thumbnail, PrinterFileThumbnailFn callback)
{
    if (m_printer_agent)
        return m_printer_agent->get_printer_file_thumbnail(dev_id, root, file, thumbnail, std::move(callback));
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int NetworkAgent::read_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::uint64_t size,
                                    PrinterFileChunkFn chunk, PrinterFileReadFn done)
{
    if (m_printer_agent)
        return m_printer_agent->read_printer_file(dev_id, root, path, size, std::move(chunk), std::move(done));
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int NetworkAgent::read_printer_file(const std::string& dev_id, PrinterFileRoot root, const PrinterFileIdentifier& file,
                                    std::uint64_t size, PrinterFileChunkFn chunk, PrinterFileReadFn done)
{
    if (m_printer_agent)
        return m_printer_agent->read_printer_file(dev_id, root, file, size, std::move(chunk), std::move(done));
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int NetworkAgent::delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path, PrinterFileDeleteFn callback)
{
    if (m_printer_agent)
        return m_printer_agent->delete_printer_file(dev_id, root, path, callback);
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int NetworkAgent::delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const PrinterFileIdentifier& file,
                                      PrinterFileDeleteFn callback)
{
    if (m_printer_agent)
        return m_printer_agent->delete_printer_file(dev_id, root, file, std::move(callback));
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

bool NetworkAgent::supports_files_batch(const std::string& dev_id) const
{
    if (m_printer_agent)
        return m_printer_agent->supports_files_batch(dev_id);
    return false;
}

int NetworkAgent::delete_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::vector<std::string>& paths,
                                       PrinterFileDeleteBatchFn callback)
{
    if (m_printer_agent)
        return m_printer_agent->delete_printer_files(dev_id, root, paths, std::move(callback));
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int NetworkAgent::delete_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::vector<PrinterFileIdentifier>& files,
                                       PrinterFileDeleteBatchFn callback)
{
    if (m_printer_agent)
        return m_printer_agent->delete_printer_files(dev_id, root, files, std::move(callback));
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int NetworkAgent::get_printer_file_metadata(const std::string& dev_id, const std::string& path, PrinterFileMetadataFn callback)
{
    if (m_printer_agent)
        return m_printer_agent->get_printer_file_metadata(dev_id, path, callback);
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int NetworkAgent::get_printer_file_metadata_batch(const std::string& dev_id, PrinterFileRoot root, const std::vector<std::string>& paths,
                                                  PrinterFileMetadataBatchFn callback)
{
    if (m_printer_agent)
        return m_printer_agent->get_printer_file_metadata_batch(dev_id, root, paths, std::move(callback));
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int NetworkAgent::fetch_printer_model_archive(const std::string& dev_id, const std::string& path,
                                              const std::vector<std::string>& plate_thumbnails,
                                              PrinterFileModelArchiveFn callback)
{
    if (m_printer_agent)
        return m_printer_agent->fetch_printer_model_archive(dev_id, path, plate_thumbnails, std::move(callback));
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int NetworkAgent::read_project_file(const std::string& dev_id, const std::string& rel_path, PrinterProjectFileFn callback)
{
    if (m_printer_agent)
        return m_printer_agent->read_project_file(dev_id, rel_path, callback);
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int NetworkAgent::move_printer_file(const std::string& dev_id, const std::string& path, const std::string& to, PrinterFileChangeFn callback)
{
    if (m_printer_agent)
        return m_printer_agent->move_printer_file(dev_id, path, to, std::move(callback));
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int NetworkAgent::make_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback)
{
    if (m_printer_agent)
        return m_printer_agent->make_printer_directory(dev_id, path, std::move(callback));
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int NetworkAgent::remove_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback)
{
    if (m_printer_agent)
        return m_printer_agent->remove_printer_directory(dev_id, path, std::move(callback));
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int NetworkAgent::get_running_job_picture(const std::string& dev_id, const std::string& gcode_file, int plate,
                                          PrinterFileThumbnailFn callback)
{
    if (plate > 0 && boost::algorithm::iends_with(gcode_file, ".3mf"))
        return read_project_file(dev_id, "Metadata/plate_" + std::to_string(plate) + ".png", callback);
    return get_printer_file_thumbnail(dev_id, PrinterFileRoot::GCodes, gcode_file, callback);
}

} // namespace Slic3r
