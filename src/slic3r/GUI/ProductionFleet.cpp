#include "ProductionFleet.hpp"
#include "PrinterScanDialog.hpp"
#include "GUI_App.hpp"
#include "DeviceManager.hpp"
#include "DeviceCore/DevManager.h"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ProductionPlanning.hpp"
#include "slic3r/Utils/CloudProvider.hpp"
#include "slic3r/Utils/Http.hpp"
#include "slic3r/Utils/CrealityCfs.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include "slic3r/Utils/PrinterSessionRegistry.hpp"
#include "slic3r/Utils/ProductionFilamentReport.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace Slic3r::GUI {
namespace {
using Clock = std::chrono::steady_clock;
struct Request {
    std::string device, agent;
    DynamicPrintConfig connection;
    std::shared_ptr<PrinterSessionToken> session;
    std::uint64_t generation;
};
struct Report {
    Request request;
    std::vector<LoadedFilament> slots;
    Clock::time_point time;
    bool success = false;
};
struct BambuReport {
    std::weak_ptr<PrinterSessionToken> session;
    std::uint64_t generation;
    Clock::time_point last_received;
    BambuProductionFilamentReport filaments;
};
std::map<std::string, BambuReport> bambu_reports;
std::map<std::string, BambuReport> bambu_cloud_reports;

// This worker only touches copied connections and private reports. GUI presets
// and the native filament widgets are never accessed from its thread.
class FleetReader {
public:
    ~FleetReader() { stop(); }
    void stop() { cancel = true; if (worker.joinable()) worker.join(); }
    std::atomic<bool> cancel{false}, running{false};
    std::thread worker;
    std::mutex mutex;
    std::map<std::string, Report> reports;
    Clock::time_point last_scan{};

    void start(std::vector<Request> requests)
    {
        if (running || Clock::now() - last_scan < std::chrono::seconds(2)) return;
        if (worker.joinable()) worker.join();
        { std::lock_guard<std::mutex> lock(mutex); reports.clear(); }
        cancel = false;
        last_scan = Clock::now();
        running = true;
        try { worker = std::thread([this, requests = std::move(requests)] {
          try {
            for (const auto& request : requests) {
                if (cancel) break;
                Report report{request, {}, Clock::now(), false};
                try { read(report); } catch (...) { report.success = false; }
                if (cancel) break;
                report.time = Clock::now();
                std::lock_guard<std::mutex> lock(mutex);
                reports[request.device] = std::move(report);
            }
          } catch (...) { /* A failed scan leaves no fabricated report. */ }
            running = false;
        }); } catch (...) { running = false; throw; }
    }

private:
    void read(Report& report)
    {
        const auto current = [&report] {
            return report.request.session && report.request.session->connected(report.request.generation);
        };
        if (!current()) return;
        const auto& config = report.request.connection;
        std::string host = config.opt_string("print_host");
        if (host.empty()) return;
        if (host.find("://") == std::string::npos) host = "http://" + host;
        while (!host.empty() && host.back() == '/') host.pop_back();
        std::vector<std::string> paths;
        if (report.request.agent == "snapmaker") paths = {"/printer/objects/query?print_task_config"};
        else if (report.request.agent == "qidi") {
            std::string path = "/printer/objects/query?save_variables=variables&multi_color_controller=box";
            for (int i = 0; i < 16; ++i) path += "&box_stepper%20slot" + std::to_string(i) + "=runout_button";
            paths.push_back(std::move(path));
        } else paths = {"/printer/objects/query?mmu", "/printer/objects/query?box"};
        for (const auto& path : paths) {
            if (cancel || !current()) return;
            std::string body;
            auto http = Http::get(host + path);
            const auto key = config.opt_string("printhost_apikey");
            if (!key.empty()) http.header("X-Api-Key", key);
            const auto certificate = config.opt_string("printhost_cafile");
            if (!certificate.empty()) http.ca_file(certificate);
            http.direct_connection().timeout_connect(3).timeout_max(8).size_limit(2 * 1024 * 1024)
                .on_progress([this, &current](Http::Progress, bool& stop) { stop = cancel.load() || !current(); })
                .on_complete([&body](std::string value, unsigned status) { if (status == 200) body = std::move(value); })
                .on_error([](std::string, std::string, unsigned) {})
                .perform_sync();
            if (cancel || !current()) return;
            if (auto slots = production_filament_report(body)) {
                report.slots = std::move(*slots);
                report.success = true;
                return;
            }
            std::vector<CrealityCfsSlot> cfs;
            if (parse_creality_cfs_response(body, cfs)) {
                for (const auto& slot : cfs)
                    if (const auto color = production_color(slot.color))
                        report.slots.push_back({"cfs:" + std::to_string(slot.slot_index), slot.material_type, *color});
                report.success = true;
                return;
            }
        }
    }
};

FleetReader& reader() { static FleetReader value; return value; }

DynamicPrintConfig connection_for(const std::string& destination)
{
    DynamicPrintConfig result = DynamicPrintConfig::full_print_config();
    restore_scanned_printer(destination, result);
    DynamicPrintConfig connection;
    for (const char* key : {"print_host", "printhost_apikey", "printhost_cafile", "printhost_port"})
        if (const auto* option = result.option(key)) connection.set_key_value(key, option->clone());
    return connection;
}

bool pulls(const std::string& agent)
{
    return agent == "snapmaker" || agent == "moonraker" || agent == "crealityprint" || agent == "qidi";
}

bool current_bambu_lan_machine(MachineObject* machine, const std::shared_ptr<PrinterSessionToken>& token)
{
    return machine && machine->is_lan_mode_printer() && machine->is_connected() && token &&
        token->connected(token->connection_generation.load());
}

MachineObject* selected_bambu_cloud_machine(DeviceManager& devices, const std::string& id)
{
    auto* agent = devices.get_agent();
    auto* machine = devices.get_selected_machine();
    if (!agent || !machine || machine->get_dev_id() != id || machine->is_lan_mode_printer() ||
        machine->printer_agent_id != BBL_PRINTER_AGENT_ID || !agent->is_server_connected(BBL_CLOUD_PROVIDER)) return nullptr;
    return machine == devices.get_user_machine(id, BBL_CLOUD_PROVIDER) ? machine : nullptr;
}
} // namespace

void record_bambu_production_filaments(const std::string& device, const nlohmann::json& payload,
    const std::shared_ptr<PrinterSessionToken>& session, std::uint64_t generation, Clock::time_point received, bool cloud)
{
    if (!session || !session->connected(generation) || !payload.is_object()) return;
    if (cloud) {
        // A timestamped retained cloud message can predate this subscription.
        const auto timestamp = payload.find("t_utc");
        if (timestamp != payload.end() && timestamp->is_number_unsigned()) {
            const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            const auto subscription_age = std::chrono::duration_cast<std::chrono::milliseconds>(
                Clock::now() - session->started_at).count();
            const auto oldest_ms = now_ms - std::min<std::chrono::milliseconds::rep>(30000, subscription_age);
            const auto millis = timestamp->get<std::uint64_t>();
            if (millis != 0 && millis < static_cast<std::uint64_t>(oldest_ms)) return;
        }
    }
    auto& report = (cloud ? bambu_cloud_reports : bambu_reports)[device];
    if (report.session.lock() != session || report.generation != generation) report = {session, generation, {}, {}};
    if (received < report.last_received) return;
    report.last_received = received;
    const auto event = payload.find("event");
    if (event != payload.end() && event->is_object() && event->contains("event") && (*event)["event"] == "client.disconnected") {
        report.filaments = {};
        if (cloud) session->set_connection_state(PrinterControlState::offline);
        return;
    }
    const auto* agent = wxGetApp().getAgent();
    const auto printer = agent ? (cloud ? agent->get_printer_agent() : agent->printer_session_agent(device)) : nullptr;
    report.filaments.update(payload, received, [&printer](const std::string& setting_id, const std::string& type) {
        if (setting_id.empty()) return type;
        const auto printer_filament_id = printer ? printer->from_orca_filament_id(setting_id) : setting_id;
        if (printer_filament_id == "GFS00") return std::string("PLA-S");
        if (printer_filament_id == "GFS01") return std::string("PA-S");
        return MachineObject::setting_id_to_type(setting_id, type);
    });
}

std::vector<ProductionPrinter> production_printers()
{
    std::vector<ProductionPrinter> result;
    auto* devices = wxGetApp().getDeviceManager();
    if (!devices) return result;
    const auto* agent = devices->get_agent();
    auto machines = devices->get_user_machinelist();
    for (const auto& [id, machine] : devices->get_local_machinelist()) {
        if (!machine) continue;
        const bool connected = machine->printer_agent_id == BBL_PRINTER_AGENT_ID ?
            current_bambu_lan_machine(machine, agent ? agent->printer_session_token(id) : nullptr) : machine->is_connected();
        if (connected || !machines.count(id)) machines[id] = machine;
    }
    for (const auto& [id, machine] : machines) {
        if (!machine || !machine->is_connected()) continue;
        ProductionPrinter printer;
        printer.device = id;
        printer.name = machine->get_dev_name();
        printer.agent = machine->printer_agent_id;
        printer.destination = saved_production_destination(id);
        const bool bambu = printer.agent == BBL_PRINTER_AGENT_ID;
        const bool cloud = bambu && !machine->is_lan_mode_printer() && selected_bambu_cloud_machine(*devices, id) == machine;
        const auto session = agent && (cloud || machine->is_lan_mode_printer()) ?
            (cloud ? agent->bambu_cloud_subscription_token(id) : agent->printer_session_token(id)) : nullptr;
        const auto generation = session ? session->connection_generation.load() : 0;
        const bool confirmed = session && session->connected(generation);
        printer.connected = !bambu || confirmed;
        printer.busy = printer.connected && (machine->is_in_printing() || machine->is_in_printing_pause());
        printer.state = printer.destination.empty() ? "setup" : "unavailable";
        if (printer.destination.empty()) {
            result.push_back(std::move(printer));
            continue;
        }
        if (pulls(printer.agent) && confirmed) {
            const auto connection = connection_for(printer.destination);
            auto& service = reader();
            std::lock_guard<std::mutex> lock(service.mutex);
            const auto found = service.reports.find(id);
            if (found != service.reports.end() && session->connected(generation) &&
                found->second.request.session == session && found->second.request.generation == generation &&
                found->second.request.connection == connection &&
                Clock::now() - found->second.time < std::chrono::seconds(90)) {
                printer.state = found->second.success ? "reported" : "failed";
                if (found->second.success) printer.filaments = found->second.slots;
            } else printer.state = service.running ? "checking" : "rescan";
        } else if (bambu && confirmed) {
            printer.state = "stale";
            const auto& reports = cloud ? bambu_cloud_reports : bambu_reports;
            const auto found = reports.find(id);
            if (found != reports.end() && found->second.session.lock() == session && found->second.generation == generation)
                if (auto slots = found->second.filaments.fresh(Clock::now()); slots && session->connected(generation)) {
                    printer.filaments = std::move(*slots);
                    printer.state = "reported";
                }
        }
        result.push_back(std::move(printer));
    }
    return result;
}

void rescan_production_printers()
{
    if (reader().running) return;
    std::vector<Request> requests;
    auto* devices = wxGetApp().getDeviceManager();
    auto* agent = devices ? devices->get_agent() : nullptr;
    if (!agent) return;
    for (const auto& printer : production_printers()) {
        if (!printer.connected || printer.destination.empty()) continue;
        const auto lan_session = agent->printer_session_token(printer.device);
        auto* machine = devices->get_local_machine(printer.device);
        const bool cloud = printer.agent == BBL_PRINTER_AGENT_ID && !current_bambu_lan_machine(machine, lan_session);
        if (cloud) {
            // The native cloud command path falls back to a retained LAN
            // transport for this device ID, so avoid an ambiguous route.
            if (lan_session && lan_session->valid) continue;
            machine = selected_bambu_cloud_machine(*devices, printer.device);
        }
        const auto session = cloud ? agent->bambu_cloud_subscription_token(printer.device) : lan_session;
        if (!session) continue;
        const auto generation = session->connection_generation.load();
        if (!session->connected(generation)) continue;
        if (pulls(printer.agent)) {
            requests.push_back({printer.device, printer.agent, connection_for(printer.destination), session, generation});
        } else if (printer.agent == BBL_PRINTER_AGENT_ID) {
            if (machine && machine->is_lan_mode_printer() != cloud) {
                const auto requested = Clock::now();
                if (machine->command_request_push_all() == 0)
                    (cloud ? bambu_cloud_reports : bambu_reports)[printer.device] = {session, generation, requested, {}};
            }
        }
    }
    if (!requests.empty()) reader().start(std::move(requests));
}
void cancel_production_rescan() { reader().cancel = true; }
void shutdown_production_rescan() { reader().stop(); bambu_reports.clear(); bambu_cloud_reports.clear(); }
bool production_rescan_running() { return reader().running; }

} // namespace Slic3r::GUI
