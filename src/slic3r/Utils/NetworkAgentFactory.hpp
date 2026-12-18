#ifndef __NETWORK_AGENT_FACTORY_HPP__
#define __NETWORK_AGENT_FACTORY_HPP__

#include "CloudProvider.hpp"
#include "ICloudServiceAgent.hpp"
#include "IPrinterAgent.hpp"
#include "NetworkAgent.hpp"
#include "OrcaCloudServiceAgent.hpp"
#include "BBLCloudServiceAgent.hpp"
#include "BBLNetworkPlugin.hpp"
#include "libslic3r/AppConfig.hpp"
#include <memory>
#include <string>
#include <string_view>
#include <functional>
#include <utility>
#include <vector>

namespace Slic3r {
inline constexpr char ORCA_PRINTER_AGENT_ID[] = "orca";
inline constexpr char BBL_PRINTER_AGENT_ID[] = "bbl";
inline constexpr char MOONRAKER_PRINTER_AGENT_ID[] = "moonraker";
inline constexpr char QIDI_PRINTER_AGENT_ID[] = "qidi";
inline constexpr char SNAPMAKER_PRINTER_AGENT_ID[] = "snapmaker";
inline constexpr char CREALITYPRINT_PRINTER_AGENT_ID[] = "crealityprint";

// Whether the agent with this id hands the device layer its printers' messages in OPCP, so the OPCP
// parser reads them and MachineObject::is_opcp() is true for its printers. Only the Orca agent does
// today; an agent that converts its printer's messages to OPCP is added here.
inline bool agent_delivers_opcp(std::string_view agent_id) { return agent_id == ORCA_PRINTER_AGENT_ID; }

// Factory function type for creating printer agents
using PrinterAgentFactory =
    std::function<std::shared_ptr<IPrinterAgent>(std::shared_ptr<ICloudServiceAgent> cloud_agent, const std::string& log_dir)>;

// Information about a registered printer agent
struct PrinterAgentInfo
{
    std::string id;                // Registry/config key, e.g. "orca" or a plugin AgentInfo::id
    std::string display_name;      // e.g., "Orca Native", "Bambu Lab"
    std::string plugin_identifier; // Empty for built-ins, otherwise <plugin_key>;<uuid>;<capability_name>
    PrinterAgentFactory factory;   // Function to create the agent

    bool is_plugin() const { return !plugin_identifier.empty(); }
    PrinterAgentInfo(const std::string& id_, const std::string& display_name_, PrinterAgentFactory factory_)
        : id(id_), display_name(display_name_), factory(std::move(factory_))
    {}

    PrinterAgentInfo(const std::string& id_,
                     const std::string& display_name_,
                     const std::string& plugin_identifier,
                     PrinterAgentFactory factory_)
        : id(id_), display_name(display_name_), plugin_identifier(plugin_identifier), factory(std::move(factory_))
    {}
};

/**
 * NetworkAgentFactory - Factory for creating network agent instances
 *
 * This factory creates cloud agents and printer agents for the networking subsystem.
 * The architecture separates cloud services (authentication, project sync) from
 * printer communication (device discovery, print jobs).
 *
 * Startup flow:
 *   1. Call register_all_agents() during app initialization
 *   2. Cloud agent created at startup via create_agent_from_config()
 *   3. Printer agent created on-demand when a printer is selected
 *
 * Usage:
 *   // At app startup (before any agent creation)
 *   NetworkAgentFactory::register_all_agents();
 *
 *   // Create NetworkAgent with cloud agent only
 *   auto agent = create_agent_from_config(log_dir, app_config);
 *
 *   // When printer is selected - create printer agent from registry
 *   auto printer = NetworkAgentFactory::create_printer_agent_by_id("orca", cloud, log_dir);
 */
class NetworkAgentFactory
{
public:
    // ========================================================================
    // Printer Agent Registry
    // ========================================================================

    /**
     * Register all built-in printer agents.
     * Must be called once during application initialization, before any
     * calls to get_registered_printer_agents() or create_printer_agent_by_id().
     */
    static void register_all_agents();

    /**
     * Register a printer agent type
     *
     * @param id Unique identifier for the agent (e.g., "orca", "bbl")
     * @param display_name Human-readable name for UI
     * @param factory Factory function to create the agent
     * @return true if registration succeeded, false if already registered
     */
    static bool register_printer_agent(const std::string& id, const std::string& display_name, PrinterAgentFactory factory);

    /**
     * Remove a printer agent type and its cached instance, disconnecting the instance if it was used.
     * For tests: it only removes the registration. Unlike deregister_python_printer_agent() it does no
     * GUI-side cleanup: it neither stops the agent's discovery nor clears it as the live agent.
     *
     * @return true if the agent was registered
     */
    static bool unregister_printer_agent(const std::string& id);

    /**
     * Check if an agent registry/config key is registered
     */
    static bool is_printer_agent_registered(const std::string& id);

    /**
     * Get info about a registered agent by registry/config key
     */
    static const PrinterAgentInfo* get_printer_agent_info(const std::string& id);

    /**
     * Return the full plugin reference for a plugin-backed printer agent ID, or empty for built-ins.
     */
    static std::string get_printer_agent_plugin_identifier(const std::string& id);

    /**
     * Get all registered printer agents (for UI population)
     */
    static std::vector<PrinterAgentInfo> get_registered_printer_agents();

    /**
     * Create a printer agent by registry/config key
     *
     * Returns a cached instance if one exists for the given key, otherwise
     * creates a new agent via the registered factory and caches it. The agent is marked as used,
     * so the cache disconnects it when it lets it go (shutdown, plugin reload or unload).
     *
     * @param id Agent registry/config key to create
     * @param cloud_agent Cloud agent for token access
     * @param log_dir Directory for log files
     * @return Shared pointer to IPrinterAgent, or nullptr if ID not found
     */
    static std::shared_ptr<IPrinterAgent> create_printer_agent_by_id(const std::string& id,
                                                                     std::shared_ptr<ICloudServiceAgent> cloud_agent,
                                                                     const std::string& log_dir);

    /**
     * Create every registered agent that is not cached yet, and hand each cached one its cloud agent
     * again. Called whenever networking is (re)built, so every agent exists from startup and none is
     * created later as a side effect. A Python agent is cached when it registers instead. Cheap: the
     * built-in constructors do no I/O and start no threads. Not marked as selected.
     *
     * @param cloud_agent_for Cloud agent for each agent, by agent id
     */
    static void create_printer_agents(const std::function<std::shared_ptr<ICloudServiceAgent>(const std::string&)>& cloud_agent_for,
                                      const std::string&                                                            log_dir);

    /**
     * The cached instance for `id`, or nullptr when that agent has not been created. Creates
     * nothing. Used to resolve per-device state, such as error lookup, by the agent id stored
     * on the device rather than by the currently selected agent.
     */
    static std::shared_ptr<IPrinterAgent> find_cached_printer_agent(const std::string& id);

    /**
     * The agents that may discover in the background: every registered agent's cached instance. Each
     * one's discovers_on_lan() then decides whether it scans, so an agent scans without a preset having
     * selected it. Creates nothing.
     */
    static std::vector<std::shared_ptr<IPrinterAgent>> get_discovery_candidates();

    /**
     * Clear the printer agent cache.
     * Calls disconnect_printer() on each cached agent and releases all shared_ptrs.
     * Should be called during application shutdown before destroying the NetworkAgent.
     */
    static void clear_printer_agent_cache();

    // ========================================================================
    // Cloud Agent Factory
    // ========================================================================

    /**
     * Create a cloud service agent based on provider type.
     * Handles authentication, project sync, and other cloud services.
     *
     * @param provider Which implementation to use (Orca or BBL)
     * @param log_dir Directory for log files
     * @return Shared pointer to ICloudServiceAgent implementation
     */
    static std::shared_ptr<ICloudServiceAgent> create_cloud_agent(const std::string& provider, const std::string& log_dir)
    {
        if (provider == ORCA_CLOUD_PROVIDER) {
            return std::make_shared<OrcaCloudServiceAgent>(log_dir);
        } else if (provider == BBL_CLOUD_PROVIDER) {
            auto& plugin = BBLNetworkPlugin::instance();
            if (!plugin.is_loaded()) {
                return nullptr;
            }
            if (!plugin.has_agent()) {
                plugin.create_agent(log_dir);
            }
            if (!plugin.has_agent()) {
                return nullptr;
            }
            return std::make_shared<BBLCloudServiceAgent>();
        }
        return nullptr;
    }

    // Plugin printer agents
    static void register_python_plugin(const std::string& plugin_key);
    static void deregister_python_plugin(const std::string& plugin_key);

    static void register_python_printer_agent(const std::string& plugin_key, const std::string& capability_name);
    static void deregister_python_printer_agent(const std::string& plugin_key, const std::string& capability_name);

private:
    // The cached agent for `id`, created if needed. `for_use` marks it as handed out to be selected,
    // which discovery's candidate list does not.
    static std::shared_ptr<IPrinterAgent> get_or_create_printer_agent(const std::string&                  id,
                                                                      std::shared_ptr<ICloudServiceAgent> cloud_agent,
                                                                      const std::string&                  log_dir,
                                                                      bool                                for_use);

    // Factory is not instantiable
    NetworkAgentFactory()                                      = delete;
    ~NetworkAgentFactory()                                     = delete;
    NetworkAgentFactory(const NetworkAgentFactory&)            = delete;
    NetworkAgentFactory& operator=(const NetworkAgentFactory&) = delete;
};

/**
 * Create a NetworkAgent from AppConfig settings (main entry point)
 *
 * Creates a NetworkAgent with cloud agent only. The printer agent is created
 * separately when a printer is selected, via create_printer_agent_by_id().
 *
 * Cloud provider: Always creates OrcaCloudServiceAgent as the primary provider.
 * Third-party cloud agents (e.g., Bambu) are created from the cloud_providers
 * AppConfig setting and added via NetworkAgent::add_cloud_agent().
 *
 * @param log_dir Directory for log files
 * @param app_config Application configuration object
 * @return NetworkAgent with cloud agent, or nullptr on failure
 */
std::unique_ptr<NetworkAgent> create_agent_from_config(const std::string& log_dir, AppConfig* app_config);

} // namespace Slic3r

#endif // __NETWORK_AGENT_FACTORY_HPP__
