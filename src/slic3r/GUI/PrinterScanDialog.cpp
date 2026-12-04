#include "PrinterScanDialog.hpp"
#include "slic3r/Utils/BambuFleet.hpp"
#include "slic3r/Utils/ICloudServiceAgent.hpp"
#include <wx/textdlg.h>
#include <wx/weakref.h>
#include "slic3r/Utils/SavedPrinterConnection.hpp"
#include "slic3r/Utils/ControlTarget.hpp"
#include "slic3r/Utils/ElegooLink.hpp"
#include "slic3r/Utils/PrinterConnectionStatus.hpp"
#include "slic3r/Utils/SavedPrinterMonitor.hpp"
#include "slic3r/Utils/PrinterDiscovery.hpp"
#include "slic3r/Utils/PrinterScan.hpp"
#include "slic3r/Utils/Http.hpp"
#include "libslic3r/DiscoveredPrinter.hpp"
#include "libslic3r/DiscoveryPolicy.hpp"
#include "libslic3r/PlatePrintBatch.hpp"
#include "libslic3r/PrinterFamily.hpp"
#include "libslic3r/SavedPrinters.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/PrintDeliveryValidation.hpp"
#include "libslic3r/ProjectProcessSettings.hpp"
#include "GUI_App.hpp"
#include "GUI.hpp"
#include "I18N.hpp"
#include "Plater.hpp"
#include "PartPlate.hpp"
#include "PlateEditingContext.hpp"
#include "ProjectTabs.hpp"
#include "PresetComboBoxes.hpp"
#include "DeviceManager.hpp"
#include "DeviceCore/DevManager.h"
#include "wxExtensions.hpp"
#include "GUI_Utils.hpp"
#include "format.hpp"
#include "MainFrame.hpp"
#include "MsgDialog.hpp"
#include "Monitor.hpp"
#include "StatusPanel.hpp"
#include "LazyPage.hpp"
#include "PrinterWebView.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/CloudProvider.hpp"
#include "libslic3r/Utils.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/ComboBox.hpp"
#include "Widgets/StateColor.hpp"
#include "DesignTokens.hpp"
#include "Typography.hpp"
#include <wx/button.h>
#include <wx/colour.h>
#include <wx/choice.h>
#include <wx/dialog.h>
#include <wx/event.h>
#include <wx/listctrl.h>
#include "Notebook.hpp"
#include "PhysicalPrinterDialog.hpp"
#include "Widgets/DialogButtons.hpp"
#include "Widgets/TextInput.hpp"
#include <wx/control.h>
#include <wx/dc.h>
#include <wx/scrolwin.h>
#include <wx/brush.h>
#include <wx/pen.h>
#include "Widgets/StateHandler.hpp"
#include <array>
#include <wx/listbase.h>
#include <wx/toplevel.h>
#include <wx/panel.h>
#include <wx/timer.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>

#include <wx/string.h>
#include <wx/variant.h>
#include <wx/vector.h>
#include <wx/gdicmn.h>
#include <nlohmann/json.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/log/trivial.hpp>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <algorithm>
#include <functional>
#include <exception>
#include <memory>
#include <mutex>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <future>
#include <utility>
#include <vector>

namespace Slic3r::GUI {
namespace {
std::string normalized_model(std::string_view value)
{
    std::string result;
    for (unsigned char ch : value)
        if (std::isalnum(ch)) result += char(std::tolower(ch));
    return result;
}

bool matches_discovered_model(const DiscoveredPrinter& printer, const std::string& vendor_id,
                              const std::string& model_name, const std::string& model_id)
{
    if (printer.model.empty()) return false;
    if (printer.model == model_name || printer.model == model_id) return true;
    if (printer.vendor != "creality" || vendor_id != "Creality") return false;
    const std::string reported = normalized_model(printer.model);
    if (reported == normalized_model(model_id)) return true;
    std::string named = normalized_model(model_name);
    if (named.rfind("creality", 0) == 0) named.erase(0, 8);
    return reported == named;
}

bool preset_matches_discovered_model(const DiscoveredPrinter& printer, const Preset& preset,
                                     const PresetBundle& bundle)
{
    const std::string model_name = preset.config.opt_string("printer_model");
    for (const auto& vendor : bundle.vendors)
        for (const auto& model : vendor.second.models)
            if (model.name == model_name)
                return matches_discovered_model(printer, vendor.second.id, model.name, model.model_id);
    return false;
}

bool repair_saved_sparkx_preset(DiscoveredPrinter& printer)
{
    if (printer.vendor != "creality" || normalized_model(printer.model) != "sparkxi7" ||
        !wxGetApp().preset_bundle) return false;
    auto& bundle = *wxGetApp().preset_bundle;
    const Preset* old = bundle.printers.find_preset(printer.preset);
    if (old && preset_matches_discovered_model(printer, *old, bundle)) return false;
    const std::string variant = old ? old->config.opt_string("printer_variant") : "0.4";
    const std::string name = "Creality SPARKX i7 " + variant + " nozzle";
    const Preset* replacement = bundle.printers.find_preset(name);
    if (!replacement || !preset_matches_discovered_model(printer, *replacement, bundle)) return false;
    printer.preset = name; // Retain the selected nozzle; discovery cannot determine its size.
    return true;
}

// The application's saved printers. Once the profile catalog is loaded, an entry
// naming another model's preset is corrected and saved. UI thread only.
SavedPrinters& saved_store()
{
    static SavedPrinters store(*wxGetApp().app_config);
    if (wxGetApp().preset_bundle && store.repair_presets(repair_saved_sparkx_preset)) wxGetApp().app_config->save();
    return store;
}

// The reference is invalidated by the next write to a saved entry; callers
// that may write while iterating use the saved_printers() copy instead.
const std::vector<DiscoveredPrinter>& saved_printer_list() { return saved_store().list(); }

std::vector<DiscoveredPrinter> saved_printers() { return saved_printer_list(); }

bool cloud_printer(const DiscoveredPrinter& p) { return p.vendor == "bambu" && p.address.empty() && !p.serial.empty(); }

std::string bambu_account()
{
    auto& app = wxGetApp();
    if (!app.app_config->has_cloud_provider(BBL_CLOUD_PROVIDER) || app.app_config->get_stealth_mode()) return {};
    auto* agent = app.getAgent();
    return agent && agent->is_user_login(BBL_CLOUD_PROVIDER) ? agent->get_user_id(BBL_CLOUD_PROVIDER) : std::string();
}

std::string cloud_section(const std::string& account) { return "bambu_fleet_" + account; }

std::vector<DiscoveredPrinter> fleet_printers()
{
    auto list = saved_printers();
    const auto account = bambu_account();
    auto& config = *wxGetApp().app_config;
    const auto section = cloud_section(account);
    if (account.empty() || !config.has_section(section)) return list;
    for (const auto& entry : config.get_section(section)) {
        const auto& serial = entry.first;
        const auto j = nlohmann::json::parse(entry.second, nullptr, false);
        if (!j.is_object() || !j.contains("name") || !j["name"].is_string() ||
            !j.contains("model") || !j["model"].is_string() || !j.contains("preset") || !j["preset"].is_string()) continue;

        DiscoveredPrinter p{"bambu", j["name"].get<std::string>(), j["model"].get<std::string>(), serial, {}};
        p.preset = j["preset"].get<std::string>();
        const auto lan = std::find_if(list.begin(), list.end(), [&](const auto& item) { return item.vendor == "bambu" && item.serial == serial; });
        if (lan == list.end()) list.push_back(std::move(p));
        else *lan = std::move(p);
    }
    return list;
}

std::string project_destination(const DiscoveredPrinter& printer)
{
    if (cloud_printer(printer)) {
        // A LAN entry may have retained an older key after an explicit serial correction.
        for (const auto& lan : saved_printer_list())
            if (lan.vendor == "bambu" && lan.serial == printer.serial) return saved_store().destination(lan);
    }
    return saved_store().destination(printer);
}

std::optional<DiscoveredPrinter> saved_printer(const std::string& destination)
{
    auto lan = saved_store().find(destination);
    if (lan && (lan->vendor != "bambu" || !printer_uses_bambu_cloud(lan->serial))) return lan;
    if (destination.rfind("scanned:bambu:", 0) == 0 || lan) {
        for (const auto& p : fleet_printers())
            if (cloud_printer(p) && project_destination(p) == destination) return p;
    }
    return lan;
}

std::string saved_code(const DiscoveredPrinter& printer) { return saved_store().code(printer); }

std::string device_id(const DiscoveredPrinter& p) { return saved_printer_device_id(p); }

wxString model_label(const DiscoveredPrinter& p)
{
    if (printer_model_unconfirmed(p)) return _L("Model not confirmed");
    for (const auto& vendor : wxGetApp().preset_bundle->vendors)
        for (const auto& model : vendor.second.models)
            if (matches_discovered_model(p, vendor.second.id, model.name, model.model_id)) return from_u8(model.name);
    return p.model.empty() ? _L("Choose printer") : from_u8(p.model);
}

void apply_connection(const DiscoveredPrinter& p, DynamicPrintConfig& config)
{
    apply_saved_printer_connection(p, cloud_printer(p) ? std::string() : saved_code(p), config);
}

// The connection choice for a family; another ID shows the generic Klipper host.
int family_choice(const std::string& id)
{
    const auto& families = printer_families();
    const auto at = [&families](const std::string& wanted) {
        return std::find_if(families.begin(), families.end(), [&](const PrinterFamily& family) { return wanted == family.id; });
    };
    const auto found = at(id);
    return int((found != families.end() ? found : at("moonraker")) - families.begin());
}

static DiscoveryScanGate discovery_scan_gate;

// Native control sessions held by the application's network agent. Devices shows
// a printer through Orca's preset-selection path instead (GUI_App::switch_printer_agent
// and select_machine), which also installs the visible agent, starts discovery for
// Prepare and leaves Bambu machines to their own list; opening sessions there would
// change ordinary preset selection. Both paths share the device ID, transport cache
// key, saved_printer_connection_params and the access-code placeholder, so the view
// reaches NetworkAgent::connect_printer with equal parameters and reuses this attempt.
class AppPrinterSessions final : public SavedPrinterSessions
{
public:
    bool ready() override
    {
        return wxGetApp().initialized() && wxGetApp().getAgent() && wxGetApp().getDeviceManager();
    }
    std::optional<SavedPrinterSession> find(const std::string& id, bool receiving, Clock::time_point now) override
    {
        auto* agent = wxGetApp().getAgent();
        const auto token = agent ? agent->printer_session_token(id) : nullptr;
        if (!token) return std::nullopt;
        return SavedPrinterSession{token->state.load(), token->recovery_deferred(now),
                                   token->needs_reconnect(receiving, now), token->error()};
    }
    SavedPrinterSessionStart open(const DiscoveredPrinter& printer) override
    {
        using Start = SavedPrinterSessionStart;
        auto* network = wxGetApp().getAgent();
        auto* devices = wxGetApp().getDeviceManager();
        const auto* preset = wxGetApp().preset_bundle->printers.find_preset(printer.preset);
        if (!network || !devices || !preset || preset->printer_technology() != ptFFF) return Start::not_opened;
        DynamicPrintConfig config = preset->config;
        apply_connection(printer, config);
        const auto backend = config.opt_string("printer_agent");
        if (backend == "orca" || !NetworkAgentFactory::is_printer_agent_registered(backend)) return Start::not_opened;
        if (backend == "bbl" && !NetworkAgent::is_network_module_loaded()) return Start::not_opened;
        const auto id = device_id(printer);
        PrinterConnectionParams params;
        if (!saved_printer_connection_params(id, params)) return Start::not_opened;
        if (backend == "bbl" && params.password.empty()) return Start::missing_credentials;
        // A retry obtains a new SDK handle. A queued callback from the retired
        // attempt retains its invalid token; it cannot inherit new callback storage.
        if (const auto token = network->printer_session_token(id); token && token->valid &&
            !network->expire_printer_session(id)) return Start::not_opened;
        if (auto old = network->printer_session_agent(id)) NetworkAgentFactory::release_printer_agent(old);
        auto transport = NetworkAgentFactory::create_printer_agent_by_id(
            backend, network->get_cloud_agent(backend == "bbl" ? BBL_CLOUD_PROVIDER : ORCA_CLOUD_PROVIDER), data_dir(), id);
        if (!transport) return Start::no_transport;
        params.username = transport->default_lan_username();
        BBLocalMachine machine;
        machine.dev_id = id;
        machine.dev_ip = backend == "bbl" ? printer.address : id;
        machine.dev_name = printer.name;
        machine.printer_type = params.model_id;
        machine.printer_agent_id = backend;
        auto* obj = devices->get_local_machine(id);
        if (obj && obj->printer_agent_id != backend) return Start::not_opened;
        if (!obj) obj = devices->insert_local_device(machine, "lan", "free", "", lan_access_code(params.password));
        if (!obj) return Start::not_opened;
        obj->set_dev_name(printer.name);
        obj->set_dev_ip(machine.dev_ip);
        obj->set_access_code(lan_access_code(params.password), false);
        return network->connect_printer(params, std::move(transport)) == 0 ? Start::started : Start::failed;
    }
    bool expire(const std::string& id) override
    {
        auto* agent = wxGetApp().getAgent();
        return agent && agent->expire_printer_session(id);
    }
};

// Machine records that control connections update.
class AppPrinterMachines final : public SavedPrinterMachines
{
    static std::optional<SavedPrinterMachine> status(MachineObject* machine)
    {
        if (!machine) return std::nullopt;
        return SavedPrinterMachine{machine->is_connected(), machine->is_connecting(), machine->is_in_printing(),
                                   machine->is_in_printing_pause(), machine->mc_print_percent,
                                   machine->print_status.empty() ? machine->iot_print_status : machine->print_status};
    }
public:
    std::optional<SavedPrinterMachine> local(const std::string& id) override
    {
        auto* devices = wxGetApp().getDeviceManager();
        return status(devices ? devices->get_local_machine(id) : nullptr);
    }
    std::optional<SavedPrinterMachine> selected(const std::string& id) override
    {
        auto* devices = wxGetApp().getDeviceManager();
        auto* machine = devices ? devices->get_selected_machine() : nullptr;
        return status(machine && machine->get_dev_id() == id ? machine : nullptr);
    }
    void mark_offline(const std::string& id) override
    {
        auto* devices = wxGetApp().getDeviceManager();
        if (auto* machine = devices ? devices->get_local_machine(id) : nullptr) {
            machine->set_online_state(false);
            machine->set_lan_mode_connection_state(false);
        }
    }
};

// Saved printers' availability and control state. UI thread only.
SavedPrinterMonitor& printer_monitor()
{
    auto& store = saved_store(); // Applies a pending profile repair first.
    static AppPrinterSessions sessions;
    static AppPrinterMachines machines;
    static SavedPrinterMonitor instance(store, sessions, machines);
    return instance;
}

wxDEFINE_EVENT(EVT_DEVICE_LINK, wxThreadEvent);

// Drives the monitor once a second and owns its availability-check workers.
// Recreating the GUI cancels this panel's checks; the monitor keeps their outcomes.
class PrinterConnections final : public wxPanel, public SavedPrinterChecks
{
    struct Guard { std::mutex mutex; wxEvtHandler* target = nullptr; std::atomic<bool> cancelled{false}; };
    std::shared_ptr<Guard> m_guard = std::make_shared<Guard>();
    SavedPrinterMonitor& m_printer_monitor = printer_monitor();
    wxTimer m_timer;
    std::chrono::system_clock::time_point m_last_tick = std::chrono::system_clock::now();
    std::vector<std::future<void>> m_workers;
    std::vector<SavedPrinterCheck> m_pending; // Started here; result not delivered yet.
public:
    explicit PrinterConnections(wxWindow* parent) : wxPanel(parent), m_timer(this)
    {
        Hide();
        m_guard->target = this;
        Bind(EVT_DEVICE_LINK, [this](wxThreadEvent& event) {
            const auto update = event.GetPayload<SavedPrinterCheckResult>();
            if (const auto it = std::find(m_pending.begin(), m_pending.end(), update.check); it != m_pending.end())
                m_pending.erase(it);
            if (m_printer_monitor.deliver(update)) wxGetApp().app_config->save();
        });
        Bind(wxEVT_TIMER, [this](wxTimerEvent&) { tick(); });
        m_timer.Start(1000);
        tick();
    }
    ~PrinterConnections() override
    {
        m_timer.Stop();
        {
            std::lock_guard<std::mutex> lock(m_guard->mutex);
            m_guard->target = nullptr;
            m_guard->cancelled.store(true);
        }
        m_workers.clear(); // Futures join bounded, cancellable checks before the owner disappears.
        // Their queued results go with this panel; release the printers for a successor.
        for (const auto& check : m_pending)
            m_printer_monitor.deliver({check, {PrinterLinkStatus::unreachable, PrinterLinkFailure::cancelled}});
    }
    std::size_t running() override
    {
        m_workers.erase(std::remove_if(m_workers.begin(), m_workers.end(), [](auto& worker) {
            return worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        }), m_workers.end());
        return m_workers.size();
    }
    void start(const SavedPrinterCheck& check) override
    {
        m_pending.push_back(check);
        auto guard = m_guard;
        m_workers.emplace_back(std::async(std::launch::async, [guard, check] {
            SavedPrinterCheckResult update{check};
            try {
                update.result = check_printer_connection(check.printer, check.code, &guard->cancelled, &update.serial,
                                                         check.certificate, &update.certificate);
            } catch (const std::exception&) {}
            std::lock_guard<std::mutex> lock(guard->mutex);
            if (!guard->target) return;
            auto* event = new wxThreadEvent(EVT_DEVICE_LINK);
            event->SetPayload(update);
            wxQueueEvent(guard->target, event);
        }));
    }
private:
    void tick()
    {
        // Use wall time so a gap can include system sleep. Keep observing the
        // timer while a discovery scan intentionally holds connection checks.
        const auto now = std::chrono::system_clock::now();
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - m_last_tick);
        m_last_tick = now;
        if (elapsed >= std::chrono::seconds(10))
            BOOST_LOG_TRIVIAL(info) << "[PrinterLink] monitor_timer_gap_s=" << elapsed.count();
        // Checks and new sessions wait while discovery scans the network.
        if (!wxGetApp().is_closing() && !discovery_scan_gate.active()) m_printer_monitor.tick(*this);
    }
};

wxString connection_failure_label(const PrinterLinkResult& result)
{
    switch (result.failure) {
    case PrinterLinkFailure::none: return {};
    case PrinterLinkFailure::cancelled: return _L("Connection check cancelled");
    case PrinterLinkFailure::missing_credentials: return _L("Enter the printer's access code");
    case PrinterLinkFailure::invalid_address: return _L("Check the saved printer address");
    case PrinterLinkFailure::identity_mismatch: return _L("Printer identity changed — check the saved address");
    case PrinterLinkFailure::certificate_changed: return _L("Printer identity changed — check its address. If you reset or replaced it, re-enter its access code in Edit printer.");
    case PrinterLinkFailure::timeout: return _L("Printer did not respond in time");
    case PrinterLinkFailure::connection_refused: return _L("Printer refused the connection");
    case PrinterLinkFailure::unreachable: return _L("Could not reach the printer");
    case PrinterLinkFailure::handshake: return _L("Could not establish a secure connection");
    case PrinterLinkFailure::send: return _L("Could not send the connection request");
    case PrinterLinkFailure::receive: return _L("Connection closed before the printer replied");
    case PrinterLinkFailure::invalid_response: return _L("Unexpected reply from the printer");
    case PrinterLinkFailure::credentials_rejected: return _L("Access denied — check the access code or API key");
    case PrinterLinkFailure::service_rejected: return _L("Printer rejected the connection request");
    case PrinterLinkFailure::printer_not_ready: return _L("Printer service is available, but the printer is not ready");
    case PrinterLinkFailure::printer_busy: return _L("Printer is busy");
    case PrinterLinkFailure::print_finished: return _L("Print finished — clear the bed and confirm on the printer");
    case PrinterLinkFailure::http_error: return wxString::Format(_L("Printer returned HTTP %u"), result.http_status);
    case PrinterLinkFailure::request_failed: return _L("Connection check failed — check the address and network");
    }
    return {};
}

wxString control_failure_label(const std::string& reason)
{
    if (reason == "bambu_worker_start_failed" || reason == "bambu_worker_missing")
        return _L("Porca could not start this printer's connection. Reinstall Porca, then restart it.");
    if (reason == "bambu_create_null" || reason == "bambu_create_duplicate")
        return _L("Bambu connection support could not start for this printer. Restart Porca. If this continues, reinstall Bambu connection support.");
    if (reason == "bambu_library_load_failed" || reason == "bambu_missing_symbols" || reason == "bambu_unsupported_version")
        return _L("Bambu connection support could not be loaded. Reinstall Bambu connection support, then restart Porca.");
    if (reason == "bambu_config_failed" || reason == "bambu_country_failed" || reason == "bambu_cert_failed")
        return _L("Bambu connection settings could not be opened. Check that Porca can access its local settings and certificates, then restart it.");
    if (reason == "bambu_worker_exited" || reason == "bambu_worker_protocol_failed")
        return _L("The printer connection stopped unexpectedly. Porca will retry. If this continues, restart Porca.");
    if (reason == "bambu_start_failed") return _L("Bambu connection support could not connect. Restart Porca, then check the printer and network.");
    if (reason == "bambu_connection_failed") return _L("Could not connect to this printer. Check the printer and network. Porca will retry.");
    return {};
}

// The one mapping from a saved printer's state to its label. The list column
// abbreviates connection problems that the detail view explains.
wxString status_label(const SavedPrinterSnapshot& status, bool abbreviated = false)
{
    using State = SavedPrinterState;
    using Reason = SavedPrinterReason;
    switch (status.state) {
    case State::saved: return _L("Saved");
    case State::checking: {
        const auto failure = connection_failure_label(status.check);
        return failure.empty() ? _L("Checking availability…") : failure + " · " + _L("Retrying…");
    }
    case State::available: return _L("Available");
    case State::connecting:
        return status.reason == Reason::opening_controls ? _L("Connecting controls…") :
               status.reason == Reason::waiting_for_status ? _L("Waiting for printer status") : _L("Connecting…");
    case State::connected: return _L("Connected");
    case State::printing:
        return status.reason == Reason::paused ? _L("Paused") : wxString::Format(_L("Printing %d%%"), status.progress);
    case State::stale: return _L("Status out of date");
    case State::rejected:
        if (status.reason == Reason::controls_rejected) return _L("Access denied — check the saved code");
        break;
    case State::offline:
        if (abbreviated && status.reason != Reason::none) return _L("Connection unavailable");
        if (const auto text = control_failure_label(status.control_error); !text.empty()) return text;
        switch (status.reason) {
        case Reason::connection_lost: return _L("Connection lost. Porca will retry.");
        case Reason::no_transport: return _L("Could not open a separate connection for this printer. Try reconnecting.");
        case Reason::connect_failed: return _L("Could not connect. Check the printer and try reconnecting.");
        case Reason::status_stopped: return _L("Stopped receiving printer status. Reconnecting shortly.");
        case Reason::attempt_timed_out: return _L("Connection timed out. Retrying shortly.");
        default: break;
        }
        break;
    case State::not_ready: break;
    }
    const auto failure = connection_failure_label(status.check);
    return failure.empty() ? _L("Offline") : failure;
}

SavedPrinterStatus::Connection status_connection(SavedPrinterState state)
{
    using Connection = SavedPrinterStatus::Connection;
    switch (state) {
    case SavedPrinterState::connected:
    case SavedPrinterState::printing: return Connection::connected;
    case SavedPrinterState::offline:
    case SavedPrinterState::rejected: return Connection::disconnected;
    default: return Connection::unknown;
    }
}

wxString printer_status_label(const DiscoveredPrinter& p) { if (cloud_printer(p)) return _L("Saved · Bambu Cloud"); return status_label(printer_monitor().snapshot(p)); }

// Adding a printer targets the visible project: the printer gets its own plate
// there, or reuses its plate in that project. Its plates in another open project
// stay in that project and only follow the saved printer's changes.
std::vector<int> device_plates(const DiscoveredPrinter& p)
{
    auto* plater = wxGetApp().plater();
    return plater ? plater->editing().assigned_plates(project_destination(p)) : std::vector<int>{};
}

int device_plate(const DiscoveredPrinter& p)
{
    const auto matches = device_plates(p);
    return matches.empty() ? -1 : matches.front();
}

// Every open project, including the visible one.
std::vector<Plater*> open_projects()
{
    auto* frame = wxGetApp().mainframe;
    if (frame && frame->m_project_tabs) return frame->m_project_tabs->workspaces();
    auto* plater = wxGetApp().plater();
    return plater ? std::vector<Plater*>{plater} : std::vector<Plater*>{};
}

bool has_plate_for(Plater& plater, const std::string& destination)
{
    return !plater.editing().assigned_plates(destination).empty();
}

// A nozzle correction must not change plates while their project is slicing.
bool slicing_printer_plates(const std::string& destination)
{
    auto* active = wxGetApp().plater();
    const auto projects = open_projects();
    return (active && active->is_background_process_slicing()) || std::any_of(projects.begin(), projects.end(),
        [&](Plater* plater) { return plater != active && plater->is_background_process_slicing() && has_plate_for(*plater, destination); });
}

struct PrinterPlateUpdate {
    std::string destination;
    DiscoveredPrinter printer;                // As saved after the change.
    std::optional<std::string> old_name;      // Plates named after the printer follow a rename.
    std::optional<DynamicPrintConfig> nozzle; // An explicit printer and nozzle correction.
};

// Updates a project's plates for a saved-printer change; false if none targets it.
// A deferred update runs while a hidden project is being activated. It records
// its own undo step and leaves the inspected device selection unchanged.
bool update_printer_plates(Plater& plater, const PrinterPlateUpdate& update, bool deferred)
{
    auto& editing = plater.editing();
    const auto assigned = editing.assigned_plates(update.destination);
    if (assigned.empty()) return false;
    if (deferred && update.nozzle) plater.take_snapshot(_u8L("Change printer nozzle"));
    auto& plates = plater.get_partplate_list();
    for (const int i : assigned) {
        auto* plate = plates.get_plate(i);
        auto& setup = plate->print_setup();
        if (update.nozzle && apply_confirmed_printer_nozzle(setup.config, *update.nozzle, update.printer.preset))
            plate->update_slice_result_valid_state(false);
        setup.destination_name = update.printer.name;
        if (update.old_name && plate->get_plate_name() == *update.old_name) plate->set_plate_name(update.printer.name);
    }
    if (plates.get_curr_plate()->print_setup().destination == update.destination) {
        if (update.nozzle) editing.load(!deferred);
        editing.route();
    }
    return true;
}

// Detaches a removed printer from a project's plates and active upload connection.
bool clear_printer_plates(Plater& plater, const std::string& destination)
{
    auto& editing = plater.editing();
    const auto assigned = editing.assigned_plates(destination);
    auto& plates = plater.get_partplate_list();
    for (const int i : assigned) {
        auto& setup = plates.get_plate(i)->print_setup();
        setup.destination.clear();
        setup.destination_name.clear();
    }
    if (std::find(assigned.begin(), assigned.end(), plates.get_curr_plate_index()) != assigned.end())
        editing.clear_destination(false);
    return !assigned.empty();
}

// A hidden project keeps its current plate's live setup in its own preset bundle
// and settings controls. It applies saved-printer changes as it is next activated,
// when that bundle's connection and printer choice can follow them.
void update_hidden_projects(const std::function<bool(Plater&)>& update)
{
    auto* frame = wxGetApp().mainframe;
    if (!frame || !frame->m_project_tabs) return;
    auto& tabs = *frame->m_project_tabs;
    for (auto* plater : tabs.workspaces())
        if (!plater->is_active_project())
            tabs.run_when_active(plater, [plater, update] { if (update(*plater)) plater->set_plater_dirty(true); });
}

void update_hidden_projects(const PrinterPlateUpdate& update)
{
    update_hidden_projects([update](Plater& project) { return update_printer_plates(project, update, true); });
}

// Writes a valid saved-printer change and applies its effects: a new connection
// drops the old control session and machine record, and the printer's plates in
// every open project follow it.
void apply_printer_edit(const SavedPrinterEdit& change, const PrinterPlateUpdate& update)
{
    if (change.reconnect)
        if (auto* agent = wxGetApp().getAgent()) agent->forget_printer_session(device_id(change.current));
    if (!change.forget_device_id.empty())
        if (auto* dev = wxGetApp().getDeviceManager()) dev->erase_local_machine(change.forget_device_id);
    saved_store().apply(change);
    printer_monitor().forget(change.current.key());
    update_printer_plates(*wxGetApp().plater(), update, false);
    wxGetApp().plater()->set_plater_dirty(true);
    update_hidden_projects(update);
    wxGetApp().app_config->save();
}

wxDEFINE_EVENT(EVT_PRINTER_SCAN, wxThreadEvent);
// A printer the scan found, or its end and whether it could search the network.
struct ScanUpdate {
    std::optional<DiscoveredPrinter> printer;
    bool available = true;
};

class BambuFleetSession
{
    std::future<BambuFleetResult> m_work;
    std::chrono::steady_clock::time_point m_received{};
public:
    std::string account;
    BambuAccountPrinters printers;
    wxString message;
    bool failed = false;
    bool busy() const { return m_work.valid(); }
    bool fresh() const { return m_received != std::chrono::steady_clock::time_point{} &&
        std::chrono::steady_clock::now() - m_received < std::chrono::minutes(2); }

    bool poll()
    {
        const auto current = bambu_account();
        const bool changed = current != account;
        if (changed) {
            m_requested.clear();
            account = current; printers.clear(); message.clear(); m_received = {}; failed = false;
        }
        if (!busy() || m_work.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return changed;
        BambuFleetResult result;
        try { result = m_work.get(); } catch (const std::exception&) {}
        if (m_requested != current || current.empty()) return true;
        printers.clear(); m_received = {};
        failed = !result.printers.has_value();
        if (result.printers) {
            printers = std::move(*result.printers);
            m_received = std::chrono::steady_clock::now();
            message = result.paired ? _L("Paired. Select the printer to add it to your fleet. If it hasn't appeared yet, refresh the list.") :
                printers.empty() ? _L("No printers on this account. Pair one with its PIN.") : _L("Select a printer to add to your fleet.");
        } else if (result.paired) message = _L("Paired. Refresh the list to find your printer.");
        else message = m_pairing ? _L("Pairing failed. Check the PIN on the printer and try again.") :
                                   _L("Could not load your Bambu printers. Refresh to try again.");
        return true;
    }

    void request(const std::string& pin = {})
    {
        poll();
        if (busy() || account.empty()) return;
        auto cloud = wxGetApp().getAgent()->get_cloud_agent(BBL_CLOUD_PROVIDER);
        if (!cloud) return;
        m_pairing = !pin.empty();
        auto binder = m_pairing ? NetworkAgentFactory::create_printer_agent_by_id("bbl", cloud, data_dir()) : nullptr;
        m_requested = account;
        message = m_pairing ? _L("Pairing printer…") : _L("Loading your Bambu printers…");
        m_work = std::async(std::launch::async, [cloud, binder, pin, user = account] {
            return load_bambu_fleet(*cloud, user, pin, [&](const std::string& code) {
                return binder ? binder->ping_bind(code) : -1;
            });
        });
    }
private:
    std::string m_requested;
    bool m_pairing = false;
};

class PrinterScanDialog final : public DPIDialog
{
public:
    explicit PrinterScanDialog(wxWindow* parent, BambuFleetSession* cloud = nullptr)
        : DPIDialog(parent, wxID_ANY, _L("Add a printer"), wxDefaultPosition, wxDefaultSize,
                    wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER), m_cloud(cloud), m_cloud_timer(this)
    {
        SetFont(wxGetApp().normal_font());
        auto* sizer = new wxBoxSizer(wxVERTICAL);
        m_status = new wxStaticText(this, wxID_ANY, _L("Searching your network…"));
        sizer->Add(m_status, 0, wxEXPAND | wxALL, FromDIP(16));
        m_list = new wxListView(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(640, 235)), wxLC_REPORT | wxLC_SINGLE_SEL);
        m_list->SetName(_L("Printers"));
        m_list->AppendColumn(_L("Printer"), wxLIST_FORMAT_LEFT, FromDIP(210));
        m_list->AppendColumn(_L("Model"), wxLIST_FORMAT_LEFT, FromDIP(170));
        m_list->AppendColumn(m_cloud ? _L("Serial number") : _L("Address"), wxLIST_FORMAT_LEFT, FromDIP(140));
        m_list->AppendColumn(_L("Status"), wxLIST_FORMAT_LEFT, FromDIP(100));
        sizer->Add(m_list, 1, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(16));

        auto* details = new wxFlexGridSizer(2, FromDIP(8), FromDIP(12));
        details->AddGrowableCol(1);
        m_preset_label = new wxStaticText(this, wxID_ANY, _L("Slice with"));
        details->Add(m_preset_label, 0, wxALIGN_CENTER_VERTICAL);
        m_presets = new ::ComboBox(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0, nullptr, wxCB_READONLY);
        m_presets->SetName(_L("Printer and nozzle"));
        details->Add(m_presets, 1, wxEXPAND);
        m_code_label = new wxStaticText(this, wxID_ANY, _L("Access code"));
        details->Add(m_code_label, 0, wxALIGN_CENTER_VERTICAL);
        m_code = new wxTextCtrl(this, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxTE_PASSWORD);
        m_code->SetName(_L("Access code"));
        details->Add(m_code, 1, wxEXPAND);
        sizer->Add(details, 0, wxEXPAND | wxALL, FromDIP(16));
        m_hint = new wxStaticText(this, wxID_ANY, _L("Select a printer to add it."));
        m_hint->Wrap(FromDIP(640));
        sizer->Add(m_hint, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(16));

        auto* actions = new wxBoxSizer(wxHORIZONTAL);
        m_rescan = new wxButton(this, wxID_ANY, m_cloud ? _L("Refresh") : _L("Scan again"));
        actions->Add(m_rescan, 0, wxRIGHT, FromDIP(8));
        auto* manual = new wxButton(this, wxID_ANY, m_cloud ? _L("Pair with PIN…") : _L("Add by address…"));
        m_pair = manual;
        actions->Add(manual, 0);
        actions->AddStretchSpacer();
        auto* close = new wxButton(this, wxID_ANY, _L("Close"));
        actions->Add(close, 0, wxRIGHT, FromDIP(8));
        m_add = new wxButton(this, wxID_ANY, _L("Add printer"));
        m_add->SetDefault();
        actions->Add(m_add, 0);
        sizer->Add(actions, 0, wxEXPAND | wxALL, FromDIP(16));
        SetSizerAndFit(sizer);
        SetMinSize(GetSize());
        CentreOnParent();
        wxGetApp().UpdateDlgDarkUI(this);

        m_list->Bind(wxEVT_LIST_ITEM_SELECTED, [this](wxListEvent&) { select(); });
        m_presets->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { update_add(); });
        m_code->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { update_add(); });
        close->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_CANCEL); });
        manual->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { if (m_cloud) pair(); else add_by_address(); });
        m_rescan->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            if (m_cloud) { m_cloud->request(); update_cloud(); }
            else start_scan();
        });
        m_add->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { add(); });
        Bind(EVT_PRINTER_SCAN, [this](wxThreadEvent& event) {
            const auto update = event.GetPayload<ScanUpdate>();
            if (update.printer) { receive(*update.printer); return; }
            m_scan.stop();
            m_rescan->Enable();
            m_status->SetLabel(m_seen.empty() ? (update.available ? _L("No printers answered. Scan again or add one by address.") :
                                                                _L("Could not search the network. Check your connection and try again.")) :
                                               wxString::Format(_L("Found %d printers. Select one to add it."), int(m_seen.size())));
        });
        if (m_cloud) {
            m_cloud->poll();
            if (!m_cloud->account.empty()) m_cloud->request();
            update_cloud();
            Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
                if (m_cloud->poll()) {
                    if (!m_cloud->account.empty() && m_cloud->account != m_list_account)
                        m_cloud->request();
                    update_cloud();
                }
            });
            m_cloud_timer.Start(300);
            return;
        }
        m_printers = saved_printers();
        for (const auto& p : m_printers) append_row(p);
        select();
        start_scan();
    }
    ~PrinterScanDialog() override { m_scan.stop(); }

private:
    wxListView* m_list = nullptr;
    wxStaticText *m_status = nullptr, *m_hint = nullptr, *m_code_label = nullptr, *m_preset_label = nullptr;
    ::ComboBox* m_presets = nullptr;
    wxTextCtrl* m_code = nullptr;
    wxButton *m_rescan = nullptr, *m_add = nullptr;
    std::vector<DiscoveredPrinter> m_printers;
    std::vector<std::string> m_preset_names;
    std::set<std::string> m_seen;
    BambuFleetSession* m_cloud;
    wxTimer m_cloud_timer;
    wxButton* m_pair = nullptr;
    std::string m_list_account;

    void update_cloud()
    {
        m_list_account = m_cloud->account;
        m_list->DeleteAllItems();
        m_printers.clear();
        m_hint->SetLabel("");
        if (m_list_account.empty()) {
            if (IsModal()) EndModal(wxID_CANCEL);
            return;
        }
        m_code->Hide(); m_code_label->Hide();
        m_rescan->Enable(!m_cloud->busy());
        m_pair->Enable(!m_cloud->busy());
        m_status->SetLabel(m_cloud->message);
        const auto saved_list = fleet_printers();
        for (const auto& [serial, row] : m_cloud->printers) {
            auto p = row.printer;
            for (const auto& saved : saved_list)
                if (saved.vendor == "bambu" && saved.serial == serial) { p.preset = saved.preset; break; }
            m_printers.push_back(p);
            append_row(p);
        }
        if (m_printers.size() == 1) m_list->Select(0);
        select();
        Layout();
    }

    void pair()
    {
        wxPasswordEntryDialog dialog(this, _L("Enter the six-character pairing PIN shown on the printer."), _L("Pair with PIN"));
        if (dialog.ShowModal() != wxID_OK) return;
        const auto pin = into_u8(dialog.GetValue());
        if (!bambu_pairing_pin_valid(pin)) {
            m_status->SetLabel(_L("Enter all six letters or numbers shown on the printer."));
            return;
        }
        if (m_list_account != bambu_account()) { m_cloud->poll(); update_cloud(); return; }
        m_cloud->request(pin);
        update_cloud();
    }

    PrinterScan m_scan{discovery_scan_gate, lan_printer_scan_producers()};

    void on_dpi_changed(const wxRect&) override
    {
        SetFont(wxGetApp().normal_font());
        Layout();
        GetSizer()->SetSizeHints(this);
    }

    void append_row(const DiscoveredPrinter& p)
    {
        const long row = m_list->InsertItem(m_list->GetItemCount(), from_u8(p.name));
        update_row(row, p);
    }
    void update_row(long row, const DiscoveredPrinter& p)
    {
        m_list->SetItem(row, 0, from_u8(p.name));
        m_list->SetItem(row, 1, model_label(p));
        m_list->SetItem(row, 2, from_u8(p.address));
        if (m_cloud) {
            m_list->SetItem(row, 2, from_u8(p.serial));
            m_list->SetItem(row, 3, p.preset.empty() ? _L("On account") : _L("Added"));
            return;
        }
        const bool lan_mode = printer_family(p.vendor).reports_lan_mode;
        m_list->SetItem(row, 3, lan_mode && !p.local_control ? _L("Check LAN mode") :
            lan_mode && discovered_printer_requires_code(p) && saved_code(p).empty() ?
                _L("Access code needed") : p.preset.empty() ? _L("Found") :
            saved_store().pending_address(p) ? _L("New address") : _L("Added"));
    }
    // Takes a valid printer: PrinterScan reports only valid sightings.
    void receive(DiscoveredPrinter p)
    {
        m_seen.insert(p.key());
        const auto existing = std::find_if(m_printers.begin(), m_printers.end(), [&p](const auto& item) { return same_discovered_printer(item, p); });
        const bool is_new = existing == m_printers.end();
        // An added printer answering elsewhere keeps its saved address until the user confirms
        // the new one; a reply from the saved address refreshes the setup the printer reports.
        const bool saved_changed = !is_new && saved_store().record_sighting(p);
        const bool setup_changed = saved_changed || (!is_new && (existing->local_control != p.local_control ||
            existing->access_code_required != p.access_code_required || existing->lan_mode != p.lan_mode));
        const long row = is_new ? long(m_printers.size()) : long(existing - m_printers.begin());
        merge_discovered_printer(m_printers, std::move(p));
        if (is_new) append_row(m_printers.back());
        else update_row(row, m_printers[size_t(row)]);
        if (m_list->GetFirstSelected() < 0) { m_list->Select(row); select(); }
        else if (m_list->GetFirstSelected() == row && setup_changed) {
            const auto code = m_code->GetValue();
            const auto chosen = m_presets->GetSelection() >= 0 ? m_preset_names[size_t(m_presets->GetSelection())] : std::string();
            select();
            m_code->ChangeValue(code);
            const auto choice = std::find(m_preset_names.begin(), m_preset_names.end(), chosen);
            if (choice != m_preset_names.end()) m_presets->SetSelection(int(choice - m_preset_names.begin()));
            update_add();
        }
        m_status->SetLabel(wxString::Format(_L("Found %d printers. You can add one while the search continues."), int(m_seen.size())));
    }
    void start_scan()
    {
        m_scan.stop();
        DeletePendingEvents();
        const auto post = [this](ScanUpdate update) {
            auto* event = new wxThreadEvent(EVT_PRINTER_SCAN);
            event->SetPayload(std::move(update));
            wxQueueEvent(this, event);
        };
        const auto started = m_scan.start({[post](DiscoveredPrinter p) { post({std::move(p)}); },
                                           [post](bool available) { post({std::nullopt, available}); }});
        if (started == PrinterScan::Start::busy) {
            m_status->SetLabel(_L("A search is already running. Wait for it to finish, then scan again."));
            return;
        }
        m_seen.clear();
        if (started == PrinterScan::Start::failed) {
            m_rescan->Enable();
            m_status->SetLabel(_L("Could not start the search. Try again."));
            return;
        }
        m_rescan->Disable();
        m_status->SetLabel(_L("Searching your network…"));
    }
    void select()
    {
        m_code->ChangeValue("");
        m_presets->Clear();
        m_preset_names.clear();
        const long row = m_list->GetFirstSelected();
        if (row < 0) {
            m_preset_label->Hide();
            m_presets->Hide();
            m_code_label->Hide();
            m_code->Hide();
            m_add->Disable();
            Layout();
            return;
        }
        const auto& p = m_printers[size_t(row)];
        const auto& family = printer_family(p.vendor);
        int selected = -1;
        auto& bundle = *wxGetApp().preset_bundle;
        const bool known_model = std::any_of(bundle.printers.begin(), bundle.printers.end(), [&p, &bundle](const auto& preset) {
            return preset_matches_discovered_model(p, preset, bundle);
        });
        for (auto& preset : bundle.printers) {
            if (preset.is_default || preset.printer_technology() != ptFFF || !preset.is_system) continue;
            const bool match = preset_matches_discovered_model(p, preset, bundle);
            // A brand-only report keeps every profile of the brand available.
            if (!match && known_model && !family.unconfirmed_model) continue;
            // Unidentified machines need an explicit choice; never select the nearest model.
            if (!match && preset.vendor && !boost::icontains(preset.vendor->name, p.vendor) && !family.generic_host) continue;
            m_preset_names.push_back(preset.name);
            const int index = int(m_preset_names.size()) - 1;
            m_presets->Append(from_u8(preset.name));
            if (preset.name == p.preset && !printer_model_unconfirmed(p)) selected = index;
            else if (selected < 0 && match && !family.explicit_nozzle && preset.config.opt_string("printer_variant") == "0.4") selected = index;
        }
        const auto* starting_preset = selected >= 0 ? bundle.printers.find_preset(m_preset_names[size_t(selected)]) : nullptr;
        const auto* nozzles = starting_preset ? starting_preset->config.option<ConfigOptionFloats>("nozzle_diameter") : nullptr;
        const bool use_starting_nozzle = p.vendor == "bambu" && nozzles && nozzles->size() == 1 &&
            std::isfinite(nozzles->values.front()) && nozzles->values.front() > 0. &&
            preset_matches_discovered_model(p, *starting_preset, bundle);
        m_preset_label->Show(!use_starting_nozzle);
        m_presets->Show(!use_starting_nozzle);
        m_presets->Enable(!m_preset_names.empty());
        m_presets->SetSelection(selected);
        if (selected < 0) m_presets->SetLabel(_L("Choose printer and nozzle"));
        const wxString setup_hint = use_starting_nozzle
            ? format_wxstr(_L("Start with %1% mm for slicing. You can change Nozzle setup in Prepare."),
                           wxString::Format("%g", nozzles->values.front()))
            : _L("Choose the printer model and installed nozzle.");
        if (m_cloud) {
            m_hint->SetLabel(m_preset_names.empty() ? _L("Install Bambu printer profiles in Printer settings to add this printer.") : setup_hint);
            m_hint->Wrap(FromDIP(640));
            update_add(); Layout(); return;
        }
        const bool needs_code = family.credential != PrinterCredential::none;
        const bool has_code = !saved_code(p).empty();
        const bool code_refused = printer_monitor().snapshot(p).check.status == PrinterLinkStatus::refused;
        m_code_label->SetLabel(family.reports_lan_mode && !discovered_printer_requires_code(p) ? _L("Access code (optional)") :
                               _(family.credential_label));
        m_code->SetName(m_code_label->GetLabel());
        m_code_label->Show(needs_code && (!has_code || code_refused));
        m_code->Show(needs_code && (!has_code || code_refused));
        m_code->Enable(needs_code && (!has_code || code_refused));
        m_add->SetLabel(p.preset.empty() ? _L("Add printer") : _L("Use printer"));
        const auto pending = saved_store().pending_address(p);
        m_hint->SetLabel(!p.local_control ? (!family.reports_lan_mode ? _L("Enable LAN mode on the printer, then scan again.") :
                        !p.lan_mode.has_value() ? _L("Check that LAN-only mode is enabled on the printer, then scan again.") :
                        _L("Enable LAN-only mode on the printer when it is idle, then scan again.")) :
                        m_preset_names.empty() ? _L("Install this printer's profiles from Printer settings, then try again.") :
                        pending ? format_wxstr(_L("This printer is saved with the address %1%. To use %2% instead, choose Use printer and confirm the change."),
                                               from_u8(p.address), from_u8(*pending)) :
                        discovered_printer_requires_code(p) && !has_code ? _L("Enter the code shown in the printer's Network settings.") + " " + setup_hint :
                        setup_hint);
        m_hint->Wrap(FromDIP(640));
        Layout();
        update_add();
    }
    void update_add()
    {
        const long row = m_list->GetFirstSelected();
        if (row < 0) { m_add->Disable(); return; }
        const auto& p = m_printers[size_t(row)];
        if (m_cloud) {
            m_add->Enable(!m_cloud->busy() && !m_list_account.empty() && m_list_account == bambu_account() && m_presets->GetSelection() >= 0);
            return;
        }
        const bool requires_code = discovered_printer_requires_code(p);
        const auto code = boost::trim_copy(into_u8(m_code->GetValue()));
        m_add->Enable(p.local_control && m_presets->GetSelection() >= 0 &&
                      (!requires_code || !saved_code(p).empty() || printer_family(p.vendor).accepts_credential(code)));
    }
    void add_by_address();
    void add();
    void keep_open_after_add()
    {
        // Loading the printer settings can activate the main frame. Restore
        // this modal after those queued UI updates, so another device can be added.
        CallAfter([this] {
            if (IsModal() && IsShown()) {
                Raise();
                m_list->SetFocus();
            }
        });
    }
};

void PrinterScanDialog::add_by_address()
{
    wxDialog dialog(this, wxID_ANY, _L("Add by address"));
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(new wxStaticText(&dialog, wxID_ANY, _L("Printer address")), 0, wxALL, FromDIP(12));
    auto* address = new wxTextCtrl(&dialog, wxID_ANY);
    address->SetName(_L("Printer address"));
    address->SetHint(_L("192.168.1.100"));
    sizer->Add(address, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(12));
    auto* vendor = new wxChoice(&dialog, wxID_ANY);
    for (const auto& family : printer_families()) vendor->Append(_(family.label));
    vendor->SetName(_L("Connection"));
    vendor->SetSelection(family_choice("moonraker"));
    sizer->Add(vendor, 0, wxEXPAND | wxALL, FromDIP(12));
    auto* serial = new wxTextCtrl(&dialog, wxID_ANY);
    serial->SetName(_L("Serial number"));
    serial->SetHint(_L("Printer serial number, if available"));
    sizer->Add(serial, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
    auto* buttons = dialog.CreateButtonSizer(wxOK | wxCANCEL);
    sizer->Add(buttons, 0, wxEXPAND | wxALL, FromDIP(12));
    dialog.SetSizerAndFit(sizer);
    dialog.SetMinSize(FromDIP(wxSize(400, -1)));
    dialog.CentreOnParent();
    wxGetApp().UpdateDlgDarkUI(&dialog);
    if (dialog.ShowModal() != wxID_OK) return;
    const auto& family = printer_families()[size_t(vendor->GetSelection())];
    DiscoveredPrinter p{family.id, into_u8(vendor->GetStringSelection()), "", into_u8(serial->GetValue()),
                        boost::trim_copy(into_u8(address->GetValue())), family.stored_port, true, ""};
    if (!DiscoveredPrinter::deserialize(p.serialize()) || (family.device_id == PrinterDeviceId::serial && p.serial.empty())) {
        m_hint->SetLabel(_L("Enter a valid IP address. Bambu printers also need their serial number."));
        return;
    }
    receive(std::move(p));
}

void PrinterScanDialog::add()
{
    auto* plater = wxGetApp().plater();
    if (!plater || plater->is_background_process_slicing()) {
        m_hint->SetLabel(_L("Wait for slicing to finish, then add the printer."));
        return;
    }
    const long row = m_list->GetFirstSelected();
    const int choice = m_presets->GetSelection();
    if (row < 0 || choice < 0) return;
    auto p = m_printers[size_t(row)];
    // Read before the confirmation below: scan results keep arriving while it is
    // open and can rebuild the profile list.
    const auto chosen_preset = m_preset_names[size_t(choice)];
    const auto code = boost::trim_copy(into_u8(m_code->GetValue()));
    const auto& family = printer_family(p.vendor);
    if (m_cloud) {
        if (m_cloud->busy() || m_list_account.empty() || m_list_account != bambu_account()) { m_cloud->poll(); update_cloud(); return; }
    }
    if (!m_cloud && (!p.local_control || (discovered_printer_requires_code(p) && saved_code(p).empty() && !family.accepts_credential(code)))) {
        update_add();
        return;
    }
    // Any device can answer with a saved printer's serial, and a typed address can
    // be mistaken. Saved details go to another address only when the user confirms it.
    if (const auto pending = m_cloud ? std::nullopt : saved_store().pending_address(p)) {
        MessageDialog confirm(this, format_wxstr(_L("%1% is saved with a different address.\n\nSaved address: %2%\nNew address: %3%\n\n"
                                                    "Use the new address only if you know it belongs to this printer."),
                                                 from_u8(p.name), from_u8(p.address), from_u8(*pending)),
                              _L("Change printer address?"), wxYES | wxNO | wxCANCEL | wxICON_QUESTION);
        confirm.SetButtonLabel(wxID_YES, _L("Use new address"));
        confirm.SetButtonLabel(wxID_NO, _L("Keep saved address"), true);
        const int answer = confirm.ShowModal();
        if (answer != wxID_YES && answer != wxID_NO) return;
        if (answer == wxID_YES) {
            // Only the address shown is confirmed, even if a later sighting replaced it.
            const auto change = saved_store().plan_confirmed_address(p, *pending);
            if (change.error != SavedPrinterEdit::Error::none) {
                m_hint->SetLabel(saved_store().pending_address(p) != pending ?
                    _L("The printer's address changed again. Check it, then choose Use printer again.") :
                    _L("Could not use the new address. Scan again, or change it in Edit printer."));
                return;
            }
            apply_printer_edit(change, {change.destination, change.updated});
            p.address = change.updated.address;
            m_printers[size_t(row)].address = p.address;
            update_row(row, m_printers[size_t(row)]);
        }
    }
    auto save = [&] {
        if (m_cloud) {
            wxGetApp().app_config->set(cloud_section(m_list_account), p.serial,
                nlohmann::json{{"name", p.name}, {"model", p.model}, {"preset", p.preset}}.dump());
            return project_destination(p);
        }
        const auto added = saved_store().add(p, code);
        if (added.reconnect) printer_monitor().forget(p.key());
        return added.destination;
    };
    // Importing a legacy project can reset the plate mode. Adding a device
    // explicitly opts that project into independently configured beds again.
    if (!plater->get_partplate_list().independent_setups()) plater->enable_independent_plates();
    const int own_plate = device_plate(p);
    if (own_plate >= 0) {
        // A portable project can remember this printer before it is saved locally.
        // Restore the connection without replacing that plate's edited print setup.
        p.preset = chosen_preset;
        if (family.model_from_profile) {
            const auto* chosen = wxGetApp().preset_bundle->printers.find_preset(p.preset);
            if (!chosen) return;
            p.model = chosen->config.opt_string("printer_model");
        }
        const auto destination = save();
        wxGetApp().app_config->save();
        auto& plates = plater->get_partplate_list();
        for (const int index : device_plates(p))
            plates.get_plate(index)->print_setup().destination_name = p.name;
        if (plates.get_curr_plate_index() == own_plate)
            plater->editing().load();
        else
            plates.select_plate(own_plate);
        plater->set_plater_dirty(true);
        update_hidden_projects(PrinterPlateUpdate{destination, p});
        m_printers[size_t(row)] = p;
        m_list->SetItem(row, 3, _L("Added"));
        m_hint->SetLabel(_L("Printer saved. Check this plate's printer and nozzle, then slice it again before sending."));
        keep_open_after_add();
        return;
    }
    p.preset = chosen_preset;
    auto& bundle = *wxGetApp().preset_bundle;
    auto* preset = bundle.printers.find_preset(p.preset);
    if (!preset) return;
    if (family.model_from_profile) p.model = preset->config.opt_string("printer_model");
    plater->take_snapshot(_u8L("Add printer"));
    auto& plates = plater->get_partplate_list();
    const bool new_plate = (plates.get_plate_count() != 1 ||
                            !plates.get_curr_plate()->empty() || !plates.get_curr_plate()->print_setup().destination.empty());
    if (new_plate) {
        const int index = plater->get_partplate_list().create_plate(false);
        if (index < 0) { m_hint->SetLabel(_L("Could not create another plate.")); return; }
        plater->get_partplate_list().select_plate(index);
    }
    // Enable this exact model/nozzle in the existing profile catalog.
    preset->is_visible = true;
    if (preset->vendor)
        wxGetApp().app_config->set_variant(preset->vendor->id, preset->config.opt_string("printer_model"),
                                          preset->config.opt_string("printer_variant"), true);
    bool selected = false;
    plater->update_objects_position_when_select_preset([&] {
        // The outgoing settings already belong to their plate. Choosing a new
        // device must not open the library's save/discard-preset dialog.
        bundle.physical_printers.unselect_printer();
        selected = bundle.printers.select_preset_by_name(p.preset, true);
        if (selected) bundle.update_compatible(PresetSelectCompatibleType::Always);
    });
    if (!selected) { m_hint->SetLabel(_L("Could not select the printer. Try again.")); return; }
    const auto destination = save();
    plater->editing().assign_destination(destination, p.name);
    plater->get_partplate_list().get_curr_plate()->set_plate_name(p.name);
    plater->set_plater_dirty(true);
    update_hidden_projects(PrinterPlateUpdate{destination, p});
    wxGetApp().app_config->save();
    m_printers[size_t(row)] = p;
    m_list->SetItem(row, 3, _L("Added"));
    select();
    m_hint->SetLabel(_L("Printer added. Check Nozzle setup in Prepare before slicing."));
    keep_open_after_add();
}
} // namespace

std::vector<SavedPrinterChoice> saved_printer_choices()
{
    std::vector<SavedPrinterChoice> result;
    for (const auto& p : fleet_printers())
        result.push_back({project_destination(p), p.name, p.model.empty() ? std::string() : into_u8(model_label(p)), p.preset,
                          into_u8(printer_status_label(p)), p.vendor, p.model});
    return result;
}

bool saved_printer_matches_connection(const std::string& destination, const DynamicPrintConfig& config)
{
    const auto printer = saved_printer(destination);
    auto* plater = wxGetApp().plater();
    return printer && saved_printer_connection_matches(*printer, config,
        plater ? plater->sidebar().printer_combox()->get_selected_dev_id() : std::string{});
}

PlateSendTarget saved_printer_send_target(const std::string& destination)
{
    if (const auto printer = saved_printer(destination); printer && cloud_printer(*printer))
        return {true, printer->serial};
    return plate_send_target(destination, saved_store());
}

SavedPrinterStatus saved_printer_status(const std::string& destination)
{
    const auto printer = saved_printer(destination);
    if (!printer) return {into_u8(_L("Offline")), SavedPrinterStatus::Connection::disconnected};
    if (cloud_printer(*printer)) return {into_u8(_L("Saved · Bambu Cloud")), SavedPrinterStatus::Connection::unknown};
    const auto status = printer_monitor().snapshot(*printer);
    return {into_u8(status_label(status)), status_connection(status.state)};
}

namespace {
bool apply_saved_printer(const DiscoveredPrinter& p, bool new_job = false)
{
    auto* plater = wxGetApp().plater();
    auto& bundle = *wxGetApp().preset_bundle;
    auto* preset = bundle.printers.find_preset(p.preset);
    if (!plater || !preset || preset->printer_technology() != ptFFF) return false;
    const std::string preset_name = preset->name;
    const auto destination = project_destination(p);
    // Bambu's native send dialog checks the mounted nozzle. Its starting
    // preset must not overwrite a matching model's deliberate plate setup.
    const auto& active_config = bundle.printers.get_edited_preset().config;
    const bool different_setup = p.vendor == "bambu"
        ? active_config.opt_string("printer_model") != preset->config.opt_string("printer_model")
        : !same_printer_setup(active_config, preset->config);
    if (plater->get_partplate_list().get_curr_plate()->print_setup().destination != destination || different_setup) {
        preset->is_visible = true;
        if (preset->vendor)
            wxGetApp().app_config->set_variant(preset->vendor->id, preset->config.opt_string("printer_model"),
                                              preset->config.opt_string("printer_variant"), true);
        bool selected = false;
        plater->update_objects_position_when_select_preset([&] {
            bundle.physical_printers.unselect_printer();
            bundle.printers.select_preset_by_name(preset_name, true);
            selected = bundle.printers.get_selected_preset_name() == preset_name;
            if (selected) bundle.update_compatible(PresetSelectCompatibleType::Always);
        });
        if (!selected) return false;
    }
    if (new_job) {
        if (!bundle.select_printer_defaults()) return false;
        // create_plate() normally duplicates the current job. A printer added
        // as its own empty plate must start from that printer's factory setup.
        auto& plates = plater->get_partplate_list();
        plates.get_curr_plate()->print_setup() = plates.process().derive({JobSetupSource::Kind::Printer});
    }
    plater->editing().assign_destination(destination, p.name);
    plater->set_plater_dirty(true);
    saved_store().select(p.key());
    wxGetApp().app_config->save();
    return true;
}
}

bool assign_saved_printer(const std::string& destination)
{
    const auto p = saved_printer(destination);
    auto* plater = wxGetApp().plater();
    const auto* preset = p ? wxGetApp().preset_bundle->printers.find_preset(p->preset) : nullptr;
    if (!plater || !preset || preset->printer_technology() != ptFFF ||
        wxGetApp().preset_bundle->printers.get_edited_preset().printer_technology() != ptFFF ||
        printer_control_target().inspecting() ||
        plater->is_background_process_slicing()) return false;
    Plater::SingleSnapshot single_snapshot(plater);
    if (!plater->get_partplate_list().independent_setups()) plater->enable_independent_plates();
    plater->take_snapshot(_u8L("Choose printer"));
    return apply_saved_printer(*p);
}

void clear_saved_printer_assignment()
{
    auto* plater = wxGetApp().plater();
    if (!plater || printer_control_target().inspecting() || plater->is_background_process_slicing()) return;
    plater->editing().clear_destination(true);
    plater->editing().flush();
    plater->set_plater_dirty(true);
}

int create_saved_printer_plate(const std::string& destination)
{
    const auto p = saved_printer(destination);
    auto* plater = wxGetApp().plater();
    const auto* preset = p ? wxGetApp().preset_bundle->printers.find_preset(p->preset) : nullptr;
    if (!plater || !preset || preset->printer_technology() != ptFFF ||
        wxGetApp().preset_bundle->printers.get_edited_preset().printer_technology() != ptFFF ||
        printer_control_target().inspecting() ||
        plater->is_background_process_slicing()) return -1;
    Plater::SingleSnapshot single_snapshot(plater);
    auto& plates = plater->get_partplate_list();
    if (!plates.independent_setups()) plater->enable_independent_plates();
    if (!plater->editing().prepare_switch(plates.get_plate_count())) return -1;
    plater->take_snapshot(_u8L("New plate for printer"));
    const int index = plates.create_plate(false);
    if (index < 0) return -1;
    const int previous = plates.get_curr_plate_index();
    if (plates.select_plate(index) < 0 || !apply_saved_printer(*p, true)) {
        plates.select_plate(previous);
        plates.delete_plate(index);
        return -1;
    }
    plates.get_plate(index)->set_plate_name(p->name);
    return index;
}

std::string scanned_printer_destination(const std::string& id)
{
    if (printer_uses_bambu_cloud(id)) {
        for (const auto& p : fleet_printers())
            if (cloud_printer(p) && p.serial == id) return project_destination(p);
    }
    return saved_store().destination_for_device(id);
}

std::string saved_production_destination(const std::string& id)
{
    const auto* bundle = wxGetApp().preset_bundle;
    if (!bundle || id.empty()) return {};
    for (const auto& printer : fleet_printers()) {
        if (device_id(printer) != id || printer.preset.empty()) continue;
        const auto* preset = bundle->printers.find_preset(printer.preset);
        if (!preset || preset->is_default || preset->printer_technology() != ptFFF) continue;
        const auto* area = preset->config.option<ConfigOptionPoints>("printable_area");
        const auto* nozzles = preset->config.option<ConfigOptionFloats>("nozzle_diameter");
        if (!area || area->values.size() < 3 || !nozzles || nozzles->values.empty() ||
            std::any_of(nozzles->values.begin(), nozzles->values.end(), [](double size) { return !std::isfinite(size) || size <= 0; })) continue;
        return project_destination(printer);
    }
    return {};
}

std::string restore_scanned_printer(const std::string& destination, DynamicPrintConfig& config)
{
    if (auto p = saved_printer(destination)) {
        apply_connection(*p, config);
        return device_id(*p);
    }
    // The same device a send of this plate is pinned to.
    return saved_store().device_for_destination(destination);
}

std::string scanned_printer_name(const std::string& destination)
{
    const auto printer = saved_printer(destination);
    return printer ? printer->name : std::string();
}

bool missing_scanned_printer(const std::string& destination)
{
    if (boost::starts_with(destination, saved_printer_prefix)) return !saved_printer(destination);
    if (!boost::starts_with(destination, "scanned-id:") || saved_printer(destination)) return false;
    const auto local = local_printer_destination(destination, *wxGetApp().app_config);
    auto* devices = wxGetApp().getDeviceManager();
    return local.empty() || !devices || (!devices->get_local_machine(local) && !devices->get_my_machine(local));
}

void ensure_scanned_printer(const std::string& destination)
{
    const auto p = saved_printer(destination);
    auto* devices = wxGetApp().getDeviceManager();
    const auto* family = p ? &printer_family(p->vendor) : nullptr;
    if (!family || cloud_printer(*p) || family->device_id != PrinterDeviceId::serial || !devices) return;
    BBLocalMachine machine;
    machine.dev_name = p->name;
    machine.dev_id = p->serial;
    machine.dev_ip = p->address;
    machine.printer_type = p->model;
    machine.printer_agent_id = family->agent;
    if (auto* obj = devices->insert_local_device(machine, "lan", "free", "", saved_code(*p))) {
        obj->set_dev_ip(p->address);
        obj->set_dev_name(p->name);
    }
}

void start_scanned_printer_connections(wxWindow* owner)
{
    // Parent ownership stops callbacks and polling when the application window closes.
    new PrinterConnections(owner);
}

ControlTarget& printer_control_target()
{
    // Prepare's destination, as its edited printer preset and printer chooser set it.
    class PrepareDestination final : public ControlTarget::Prepare
    {
    public:
        const DynamicPrintConfig* config() const override
        {
            auto* bundle = wxGetApp().preset_bundle;
            return bundle ? &bundle->printers.get_edited_preset().config : nullptr;
        }
        std::string selected_device() const override
        {
            auto* plater = wxGetApp().plater();
            return plater ? plater->sidebar().printer_combox()->get_selected_dev_id() : std::string();
        }
    };
    static const PrepareDestination prepare{};
    static ControlTarget target(prepare);
    return target;
}

bool saved_printer_connection_params(const std::string& id, PrinterConnectionParams& params)
{
    if (!wxTheApp || !wxGetApp().app_config || !wxGetApp().preset_bundle) return false;
    for (const auto& printer : saved_printer_list()) {
        if (device_id(printer) != id) continue;
        const auto* preset = wxGetApp().preset_bundle->printers.find_preset(printer.preset);
        if (!preset) return false;
        auto username = std::move(params.username);
        params = {};
        params.dev_id = id;
        params.username = std::move(username);
        params.host = printer.address;
        if (printer_family(printer.vendor).device_id != PrinterDeviceId::serial)
            params.host = Http::get_host_from_url(device_id(printer), &params.port);
        // No saved code means no credential: an empty key sends no X-Api-Key header.
        params.password = saved_code(printer);
        params.model_name = preset->config.opt_string("printer_model");
        for (const auto& vendor : wxGetApp().preset_bundle->vendors)
            for (const auto& model : vendor.second.models)
                if (model.name == params.model_name) params.model_id = model.model_id;
        return true;
    }
    return false;
}

namespace {
using FleetColor = DesignSystem::ColorRole;

wxColour fleet_color(FleetColor role)
{
    return wxColour(DesignSystem::color_hex(role, wxGetApp().dark_mode()));
}

struct FleetStatus {
    wxString connection, job = _L("Print status unknown");
    FleetColor color = FleetColor::InkMuted;
    bool attention = false, printing = false;
    int progress = -1;
};

FleetStatus fleet_status(const SavedPrinterSnapshot& snapshot)
{
    using State = SavedPrinterState;
    FleetStatus status;
    switch (snapshot.state) {
    case State::saved: status.connection = _L("Saved"); break;
    case State::checking: status.connection = _L("Checking…"); break;
    case State::connecting: status.connection = _L("Connecting…"); break;
    case State::stale: status.connection = _L("Status out of date"); status.attention = true; break;
    case State::offline: status.connection = _L("Offline"); status.attention = true; break;
    case State::rejected:
        status.connection = snapshot.reason == SavedPrinterReason::controls_rejected ||
            snapshot.check.failure == PrinterLinkFailure::credentials_rejected ? _L("Access denied") : _L("Connection refused");
        status.attention = true;
        break;
    case State::not_ready:
        status.connection = _L("Reachable");
        status.job = connection_failure_label(snapshot.check);
        if (status.job.empty()) status.job = _L("Not ready");
        break;
    case State::available: status.connection = _L("Reachable"); break;
    case State::connected:
    case State::printing:
        status.connection = _L("Connected");
        status.color = FleetColor::Success;
        if (snapshot.state == State::printing) {
            status.printing = true;
            status.progress = std::clamp(snapshot.progress, 0, 100);
            status.job = snapshot.reason == SavedPrinterReason::paused ? _L("Paused") :
                snapshot.reported_job == "PREPARE" ? _L("Preparing") : _L("Printing");
            status.job += wxString::Format("  %d%%", status.progress);
        } else if (snapshot.reported_job == "IDLE") status.job = _L("Idle");
        else if (snapshot.reported_job == "FINISH") status.job = _L("Finished");
        else if (snapshot.reported_job == "FAILED") { status.job = _L("Print failed"); status.attention = true; }
        break;
    }
    if (snapshot.state == State::stale || snapshot.state == State::rejected) status.color = FleetColor::Warning;
    return status;
}

// A single focusable button per printer. The model picture is loaded outside paint.
class FleetCard final : public Button {
public:
    explicit FleetCard(wxWindow* parent) : Button(parent, "") { SetStyle(ButtonStyle::Regular, ButtonType::Window); }
    void update(const DiscoveredPrinter& printer, const FleetStatus& status, bool rescale)
    {
        const wxString name = from_u8(printer.name), model = model_label(printer), address = from_u8(printer.address);
        if (rescale || !m_picture.IsOk() || m_preset != printer.preset) {
            m_preset = printer.preset;
            m_picture = fleet_printer_picture(*this, wxGetApp().preset_bundle->printers.find_preset(m_preset), 93);
            SetMinSize(FromDIP(wxSize(144, 206)));
        } else if (name == m_name && model == m_model && address == m_address && m_status.job == status.job &&
                   m_status.connection == status.connection && m_status.color == status.color) return;
        m_name = name; m_model = model; m_address = address; m_status = status;
        wxString description = name + ", " + model;
        if (!address.empty()) description += ", " + address;
        description += ", " + status.connection + ", " + status.job;
        SetName(description);
        SetToolTip(description);
        Refresh();
    }
private:
    wxBitmap m_picture;
    std::string m_preset;
    wxString m_name, m_model, m_address;
    FleetStatus m_status;
    void doRender(wxDC& dc) override
    {
        const auto size = GetClientSize();
        const int pad = FromDIP(12), art = FromDIP(102);
        dc.SetBrush(wxBrush(fleet_color(FleetColor::SurfaceRaised)));
        dc.SetPen(wxPen(fleet_color(HasFocus() ? FleetColor::Focus : (state_handler.states() & StateColor::Hovered) ? FleetColor::InkMuted : FleetColor::Line)));
        dc.DrawRoundedRectangle(0, 0, size.x, size.y, FromDIP(8));
        dc.SetClippingRegion(1, 1, size.x - 2, art - 1);
        dc.SetBrush(wxBrush(fleet_color(FleetColor::SurfaceHover)));
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.DrawRoundedRectangle(1, 1, size.x - 2, art + FromDIP(8), FromDIP(8));
        dc.DestroyClippingRegion();
        if (m_picture.IsOk()) {
            const auto image = m_picture.GetLogicalSize();
            dc.DrawBitmap(m_picture, (size.x - image.x) / 2, std::max(0, (art - image.y) / 2), true);
        }
        using Font = DesignSystem::TypeStyle;
        const auto label = [&](const wxString& text, int x, int y, Font font, FleetColor ink) {
            dc.SetFont(DesignSystem::font(font));
            dc.SetTextForeground(fleet_color(ink));
            dc.DrawText(wxControl::Ellipsize(text, dc, wxELLIPSIZE_END, std::max(1, size.x - x - pad)), x, y);
        };
        dc.SetFont(DesignSystem::font(Font::Caption));
        const auto badge = dc.GetTextExtent(m_status.connection);
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(fleet_color(FleetColor::Surface)));
        dc.DrawRoundedRectangle(FromDIP(7), FromDIP(7), badge.x + FromDIP(14), badge.y + FromDIP(6), FromDIP(4));
        label(m_status.connection, pad, FromDIP(10), Font::Caption, m_status.color);
        dc.SetPen(wxPen(fleet_color(FleetColor::Line)));
        dc.DrawLine(1, art, size.x - 1, art);
        label(m_name, pad, art + FromDIP(6), Font::Heading, FleetColor::Ink);
        label(m_model, pad, art + FromDIP(28), Font::Caption, FleetColor::InkMuted);
        if (!m_address.empty()) label(m_address, pad, art + FromDIP(46), Font::Caption, FleetColor::InkMuted);
        const int line = size.y - FromDIP(32);
        dc.DrawLine(pad, line, size.x - pad, line);
        label(m_status.job, pad, line + FromDIP(7), Font::Label, FleetColor::Ink);
        const int arrow = size.x - pad, middle = line + FromDIP(15);
        dc.SetPen(wxPen(fleet_color(FleetColor::InkMuted), FromDIP(1)));
        dc.DrawLine(arrow - FromDIP(3), middle - FromDIP(3), arrow, middle);
        dc.DrawLine(arrow, middle, arrow - FromDIP(3), middle + FromDIP(3));
        if (m_status.progress >= 0) {
            const int end = arrow - FromDIP(14), width = FromDIP(42), y = line + FromDIP(15);
            dc.SetPen(wxPen(fleet_color(FleetColor::LineControl), FromDIP(3)));
            dc.DrawLine(end - width, y, end, y);
            dc.SetPen(wxPen(fleet_color(FleetColor::Accent), FromDIP(3)));
            dc.DrawLine(end - width, y, end - width + width * m_status.progress / 100, y);
        }
    }
};

class DevicesPage final : public wxPanel {
        wxScrolledWindow* m_scroll;
        wxGridSizer* m_grid;
        wxPanel* m_fleet;
        ::TextInput* m_search;
        std::array<Button*, 3> m_filters{};
        size_t m_filter = 0;
        std::map<std::string, FleetCard*> m_cards;
        std::vector<FleetCard*> m_visible_cards;
        Button *m_fleet_refresh, *m_back, *m_code;
        bool m_scale_cards = true;
        wxStaticText *m_summary, *m_name, *m_info, *m_message, *m_connection_detail;
        wxStaticText* m_plate_hint;
        Button *m_open, *m_new_plate, *m_open_controls, *m_add, *m_reconnect, *m_manage, *m_setup;
        ::ComboBox* m_plate_choices;
        std::vector<int> m_plate_indices;
        std::vector<int> m_plate_print_indices;
        ::ComboBox* m_view;
        bool m_native = false;
        int m_native_tabs = 0;
        std::map<std::string, std::pair<PrinterWebView*, std::string>> m_web_views;
        wxPanel *m_detail, *m_empty;
        wxPanel* m_controls;
        LazyPage<MonitorPanel>* m_monitor;
        const bool m_shared_monitor;
        bool m_started_checks = false;
        MonitorPanel* m_borrowed = nullptr;
        PrinterWebView* m_web = nullptr;
        wxTimer m_timer;
        std::vector<DiscoveredPrinter> m_printers;
        std::string m_selected, m_loaded, m_open_elegoo;
        BambuFleetSession m_cloud;
        bool m_adding = false;
    public:
        DevicesPage(wxWindow* parent, LazyPage<MonitorPanel>* monitor, bool shared_monitor)
            : wxPanel(parent), m_monitor(monitor), m_shared_monitor(shared_monitor), m_timer(this)
        {
            SetFont(wxGetApp().normal_font());
            m_fleet = new wxPanel(this);
            m_fleet->SetBackgroundColour(fleet_color(FleetColor::Bg));
            auto* fleet = new wxBoxSizer(wxVERTICAL);
            auto* top = new wxBoxSizer(wxHORIZONTAL);
            auto* title = new wxStaticText(m_fleet, wxID_ANY, _L("Printer fleet"));
            title->SetFont(DesignSystem::font(DesignSystem::TypeStyle::Display));
            top->Add(title, 1, wxALIGN_CENTER_VERTICAL);
            if (m_shared_monitor) {
                auto* connection = new Button(m_fleet, _L("Current plate connection…"));
                connection->SetStyle(ButtonStyle::Regular, ButtonType::Window);
                connection->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) {
                    event.Skip(); CallAfter([this] { edit_plate_connection(); });
                });
                top->Add(connection, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
            }
            m_fleet_refresh = new Button(m_fleet, _L("Refresh"));
            m_fleet_refresh->SetStyle(ButtonStyle::Regular, ButtonType::Window);
            top->Add(m_fleet_refresh, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
            m_add = new Button(m_fleet, _L("Add printer…"));
            m_add->SetStyle(ButtonStyle::Confirm, ButtonType::Window);
            top->Add(m_add, 0, wxALIGN_CENTER_VERTICAL);
            fleet->Add(top, 0, wxEXPAND | wxALL, FromDIP(16));
            auto* tools = new wxBoxSizer(wxHORIZONTAL);
            for (size_t i = 0; i < m_filters.size(); ++i) {
                m_filters[i] = new Button(m_fleet, "");
                m_filters[i]->Bind(wxEVT_BUTTON, [this, i](wxCommandEvent& e) {
                    e.Skip(); m_filter = i; refresh();
                });
                tools->Add(m_filters[i], 0, wxRIGHT | wxALIGN_CENTER_VERTICAL, FromDIP(6));
            }
            tools->AddStretchSpacer();
            m_search = new ::TextInput(m_fleet, "", "", "", wxDefaultPosition, FromDIP(wxSize(160, -1)));
            m_search->GetTextCtrl()->SetHint(_L("Find a printer"));
            m_search->GetTextCtrl()->SetName(_L("Find a printer"));
            m_search->GetTextCtrl()->Bind(wxEVT_TEXT, [this](wxCommandEvent& e) { e.Skip(); refresh(); });
            tools->Add(m_search, 0, wxALIGN_CENTER_VERTICAL);
            fleet->Add(tools, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(16));
            m_scroll = new wxScrolledWindow(m_fleet, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL | wxTAB_TRAVERSAL);
            m_scroll->SetBackgroundColour(m_fleet->GetBackgroundColour());
            m_scroll->SetScrollRate(0, FromDIP(12));
            m_grid = new wxGridSizer(1, FromDIP(12), FromDIP(12));
            auto* rows = new wxBoxSizer(wxVERTICAL);
            rows->Add(m_grid, 0, wxEXPAND);
            m_scroll->SetSizer(rows);
            m_scroll->Bind(wxEVT_SIZE, [this](wxSizeEvent& e) { e.Skip(); layout_cards(); });
            m_summary = new wxStaticText(m_fleet, wxID_ANY, "");
            fleet->Add(m_summary, 0, wxLEFT | wxRIGHT, FromDIP(16));
            fleet->Add(m_scroll, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(16));
            m_fleet->SetSizer(fleet);

            auto* detail = m_detail = new wxPanel(this);
            detail->SetBackgroundColour(fleet_color(FleetColor::Bg));
            auto* right = new wxBoxSizer(wxVERTICAL);
            auto* heading = new wxBoxSizer(wxHORIZONTAL);
            auto* identity = new wxBoxSizer(wxVERTICAL);
            m_name = new wxStaticText(detail, wxID_ANY, _L("Select a printer"), wxDefaultPosition,
                                      wxDefaultSize, wxST_ELLIPSIZE_END | wxST_NO_AUTORESIZE);
            m_name->SetMinSize(wxSize(0, -1));
            m_name->SetFont(DesignSystem::font(DesignSystem::TypeStyle::Title));
            identity->Add(m_name, 0, wxEXPAND);
            m_info = new wxStaticText(detail, wxID_ANY, "", wxDefaultPosition,
                                      wxDefaultSize, wxST_ELLIPSIZE_END | wxST_NO_AUTORESIZE);
            m_info->SetMinSize(wxSize(0, -1));
            identity->Add(m_info, 0, wxEXPAND | wxTOP, FromDIP(4));
            heading->Add(identity, 1, wxEXPAND | wxRIGHT, FromDIP(16));
            m_back = new Button(detail, _L("All printers"));
            m_back->SetStyle(ButtonStyle::Regular, ButtonType::Window);
            heading->Prepend(m_back, 0, wxRIGHT, FromDIP(16));
            m_code = new Button(detail, _L("Update access code"));
            m_code->SetStyle(ButtonStyle::Regular, ButtonType::Window);
            heading->Add(m_code, 0, wxRIGHT, FromDIP(8));
            m_manage = new Button(detail, _L("Manage printer…"));
            m_manage->SetStyle(ButtonStyle::Regular, ButtonType::Window);
            heading->Add(m_manage, 0, wxALIGN_TOP);
            right->Add(heading, 0, wxEXPAND | wxALL, FromDIP(20));
            m_connection_detail = new wxStaticText(detail, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxST_NO_AUTORESIZE);
            m_connection_detail->SetName(_L("Connection status"));
            auto* actions = new wxBoxSizer(wxHORIZONTAL);
            actions->Add(m_connection_detail, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));
            m_reconnect = new Button(detail, _L("Refresh connection"));
            m_reconnect->SetStyle(ButtonStyle::Regular, ButtonType::Window);
            m_view = new ::ComboBox(detail, wxID_ANY, wxEmptyString, wxDefaultPosition,
                                      FromDIP(wxSize(210, -1)), 0, nullptr, wxCB_READONLY);
            m_view->SetName(_L("Printer view"));
            for (const auto& label : {_L("Status and controls"), _L("Storage"), _L("Firmware"), _L("Troubleshooting")})
                m_view->Append(label);
            m_view->SetSelection(0);
            m_view->Hide();
            actions->Add(m_view, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
            actions->Add(m_reconnect, 0, wxALIGN_CENTER_VERTICAL);
            right->Add(actions, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(20));
            m_empty = new wxPanel(detail);
            m_empty->SetBackgroundColour(detail->GetBackgroundColour());
            auto* empty = new wxBoxSizer(wxVERTICAL);
            empty->AddStretchSpacer();
            m_message = new wxStaticText(m_empty, wxID_ANY, _L("Select a printer to see its status and controls."));
            empty->Add(m_message, 0, wxALIGN_CENTER | wxALL, FromDIP(16));
            m_setup = new Button(m_empty, _L("Set up controls…"));
            m_setup->SetStyle(ButtonStyle::Regular, ButtonType::Window);
            empty->Add(m_setup, 0, wxALIGN_CENTER | wxALL, FromDIP(8));
            m_open_controls = new Button(m_empty, _L("Open printer controls"));
            m_open_controls->SetStyle(ButtonStyle::Regular, ButtonType::Window);
            m_open_controls->Hide();
            empty->Add(m_open_controls, 0, wxALIGN_CENTER | wxALL, FromDIP(8));
            m_open_controls->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) {
                event.Skip(); m_open_elegoo = m_selected; inspect();
            });
            empty->AddStretchSpacer();
            m_empty->SetSizer(empty);
            right->Add(m_empty, 1, wxEXPAND);
            // Each native page (and the website) owns its scrolling. Wrapping it
            // in another scroll window traps wheel input and enlarges the page.
            m_controls = new wxPanel(detail);
            auto* controls = new wxBoxSizer(wxVERTICAL);
            if (!m_shared_monitor) {
                m_monitor->Reparent(m_controls);
                controls->Add(m_monitor, 1, wxEXPAND);
            }
            m_controls->SetSizer(controls);
            m_controls->Hide();
            right->Add(m_controls, 1, wxEXPAND);
            auto* jobs = new wxBoxSizer(wxHORIZONTAL);
            m_plate_hint = new wxStaticText(detail, wxID_ANY, _L("No plates for this printer yet."));
            jobs->Add(m_plate_hint, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));
            m_plate_choices = new ::ComboBox(detail, wxID_ANY, wxEmptyString, wxDefaultPosition,
                                            FromDIP(wxSize(180, -1)), 0, nullptr, wxCB_READONLY);
            m_plate_choices->SetName(_L("Plates for this printer"));
            jobs->Add(m_plate_choices, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
            m_open = new Button(detail, _L("Open plate"));
            m_open->SetStyle(ButtonStyle::Regular, ButtonType::Window);
            m_new_plate = new Button(detail, _L("New plate"));
            m_new_plate->SetStyle(ButtonStyle::Regular, ButtonType::Window);
            jobs->Add(m_open, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
            jobs->Add(m_new_plate, 0, wxALIGN_CENTER_VERTICAL);
            right->Add(jobs, 0, wxEXPAND | wxALL, FromDIP(20));
            detail->SetSizer(right);
            auto* sizer = new wxBoxSizer(wxVERTICAL);
            sizer->Add(m_fleet, 1, wxEXPAND);
            sizer->Add(detail, 1, wxEXPAND);
            detail->Hide();
            SetSizer(sizer);

            m_add->Bind(wxEVT_BUTTON, [this](wxCommandEvent& e) { e.Skip(); CallAfter([this] { add_printer(); }); });
            m_back->Bind(wxEVT_BUTTON, [this](wxCommandEvent& e) { e.Skip(); show_fleet(); });
            m_code->Bind(wxEVT_BUTTON, [this](wxCommandEvent& e) { e.Skip(); CallAfter([this] { edit_code(); }); });
            m_fleet_refresh->Bind(wxEVT_BUTTON, [this](wxCommandEvent& e) {
                e.Skip();
                bool cloud = false;
                for (const auto& p : m_printers) {
                    if (cloud_printer(p)) cloud = true;
                    else printer_monitor().check_now(p.key());
                }
                if (cloud) m_cloud.request();
                refresh();
            });
            m_reconnect->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) {
                event.Skip();
                if (const auto p = selected()) {
                    if (cloud_printer(*p)) m_cloud.request();
                    else printer_monitor().check_now(p->key());
                    forget_web(p->key());
                    m_loaded.clear();
                    inspect();
                }
            });
            m_open->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) { event.Skip(); open_plate(); });
            m_new_plate->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) {
                event.Skip();
                const auto p = selected();
                if (!p) return;
                stop_inspecting();
                if (create_saved_printer_plate(project_destination(*p)) >= 0)
                    wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
                else inspect();
                refresh();
            });
            m_manage->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) {
                event.Skip();
                wxMenu menu;
                if (const auto p = selected(); p && !cloud_printer(*p)) {
                    menu.Append(wxID_EDIT, _L("Edit printer…"));
                    menu.AppendSeparator();
                }
                menu.Append(wxID_REMOVE, _L("Remove printer…"));
                menu.Bind(wxEVT_MENU, [this](wxCommandEvent& e) {
                    if (e.GetId() == wxID_EDIT) edit(); else remove();
                });
                m_manage->PopupMenu(&menu);
            });
            m_setup->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) {
                event.Skip();
                wxGetApp().show_network_plugin_download_dialog();
                m_loaded.clear();
                inspect();
            });
            m_view->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { show_view(); });
            Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
                if (IsShownOnScreen() && !m_adding) { refresh(); inspect(); }
            });
            Bind(wxEVT_DPI_CHANGED, [this](wxDPIChangedEvent& event) {
                for (auto* button : {m_add, m_open, m_new_plate, m_open_controls, m_reconnect, m_manage, m_setup, m_code, m_back, m_fleet_refresh})
                    button->Rescale();
                m_scale_cards = true;
                for (auto* filter : m_filters) filter->Rescale();
                m_search->Rescale();
                refresh();
                m_plate_choices->Rescale();
                m_view->Rescale();
                m_view->SetMinSize(FromDIP(wxSize(210, -1)));
                m_plate_choices->SetMinSize(FromDIP(wxSize(180, -1)));
                layout_detail();
                event.Skip();
            });
            Bind(wxEVT_SYS_COLOUR_CHANGED, [this](wxSysColourChangedEvent& event) {
                apply_theme();
                event.Skip();
            });
            m_detail->Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
                wrap_status();
                event.Skip();
            });
            apply_theme();
            m_timer.Start(1000);
            refresh();
        }
        ~DevicesPage() override { m_timer.Stop(); printer_control_target().stop(); }
        bool Show(bool show = true) override
        {
            const bool changed = wxPanel::Show(show);
            if (show && m_shared_monitor && !m_started_checks) {
                start_scanned_printer_connections(this);
                m_started_checks = true;
            }
            if (show && changed) {
                m_selected.clear();
                m_filter = 0;
                m_search->GetTextCtrl()->ChangeValue("");
                show_fleet();
            }
            else if (!show) { m_open_elegoo.clear(); stop_inspecting(true, false); m_controls->Hide(); }
            return changed;
        }
        void add_printer()
        {
            if (m_adding) return;
            show_fleet();
            m_adding = true;
            MessageDialog method(this, _L("How would you like to connect your printer?"),
                                 _L("Add printer"), wxYES | wxNO | wxCANCEL);
            method.SetButtonLabel(wxID_YES, _L("Bambu Cloud"), true);
            method.SetButtonLabel(wxID_NO, _L("Local network"));
            const int choice = method.ShowModal();
            if (choice == wxID_YES && prepare_bambu_account()) {
                // The web login queues the SDK account update on the app after closing.
                // Continue on the same queue so both cancellation and success are settled.
                wxGetApp().CallAfter([page = wxWeakRef<DevicesPage>(this)] {
                    if (!page || page->IsBeingDeleted() || wxGetApp().is_closing()) return;
                    if (!bambu_account().empty()) {
                        PrinterScanDialog dialog(page.get(), &page->m_cloud);
                        dialog.ShowModal();
                    }
                    if (page && !page->IsBeingDeleted()) {
                        page->m_adding = false;
                        page->refresh();
                    }
                });
                return;
            }
            if (choice == wxID_NO) {
                PrinterScanDialog dialog(this);
                dialog.ShowModal();
            }
            m_adding = false;
            refresh();
        }
        bool prepare_bambu_account()
        {
            auto& app = wxGetApp();
            if (app.app_config->get_stealth_mode()) {
                show_info(this, _L("Turn off Stealth Mode in Preferences to use Bambu Cloud."), _L("Bambu Cloud"));
                return false;
            }
            if (!NetworkAgent::is_network_module_loaded()) {
                app.show_network_plugin_download_dialog();
                if (!NetworkAgent::is_network_module_loaded()) return false;
            }
            if (!app.app_config->has_cloud_provider(BBL_CLOUD_PROVIDER)) {
                app.app_config->add_cloud_provider(BBL_CLOUD_PROVIDER);
                app.app_config->save();
            }
            if (!bambu_account().empty()) return true;
            app.request_login(false, BBL_CLOUD_PROVIDER);
            if (app.getAgent() && app.getAgent()->get_cloud_agent(BBL_CLOUD_PROVIDER)) return true;
            show_error(this, _L("Could not open the Bambu network plug-in."));
            return false;
        }
        void edit_plate_connection()
        {
            show_fleet();
            PhysicalPrinterDialog dialog(this);
            dialog.ShowModal();
        }
        void open_device(const std::string& id)
        {
            for (const auto& p : fleet_printers())
                if (device_id(p) == id) { open_detail(p.key()); return; }
            show_fleet();
        }
        void show_fleet()
        {
            m_open_elegoo.clear();
            const bool leaving_detail = m_detail->Hide();
            m_fleet->Show();
            if (leaving_detail) stop_inspecting();
            Layout(); refresh();
            if (!m_cloud.fresh() && std::any_of(m_printers.begin(), m_printers.end(), cloud_printer))
                m_cloud.request();
            const auto last = m_cards.find(m_selected);
            if (last != m_cards.end() && last->second->IsShown()) last->second->SetFocus();
        }
    private:
        void open_detail(const std::string& key)
        {
            m_selected = key;
            saved_store().select(key);
            if (const auto p = selected(); p && cloud_printer(*p) && !m_cloud.fresh()) m_cloud.request();
            m_fleet->Hide(); m_detail->Show();
            Layout(); refresh(); inspect(); m_back->SetFocus();
        }
        void layout_cards()
        {
            const int columns = std::clamp(m_scroll->GetClientSize().x / FromDIP(235), 1, 4);
            m_grid->SetCols(columns);
            m_scroll->Layout();
            m_scroll->FitInside();
        }
        FleetStatus connection_status(const DiscoveredPrinter& p) const
        {
            if (!cloud_printer(p)) return fleet_status(printer_monitor().snapshot(p));
            FleetStatus status;
            const auto it = m_cloud.printers.find(p.serial);
            status.connection = m_cloud.busy() ? _L("Checking…") : _L("Saved · Bambu Cloud");
            if (!m_cloud.busy() && m_cloud.failed) {
                status.connection = _L("Cloud unavailable"); status.attention = true;
            }
            if (m_cloud.busy() || !m_cloud.fresh()) return status;
            if (it == m_cloud.printers.end()) {
                status.connection = _L("No longer on account"); status.attention = true; return status;
            }
            const auto& row = it->second;
            if (row.online) {
                status.connection = *row.online ? _L("Online · Bambu Cloud") : _L("Offline · Bambu Cloud");
                status.attention = !*row.online;
                if (!*row.online) return status;
                status.color = FleetColor::Success;
            }
            if (row.job == "RUNNING" || row.job == "PRINTING" || row.job == "PAUSE") {
                status.job = row.job == "PAUSE" ? _L("Paused") : _L("Printing");
                status.printing = true;
            } else if (row.job == "IDLE") status.job = _L("Idle");
            else if (row.job == "FINISH") status.job = _L("Finished");
            else if (row.job == "FAILED") { status.job = _L("Print failed"); status.attention = true; }
            return status;
        }
        void refresh_cards()
        {
            bool layout_changed = m_scale_cards;
            std::set<std::string> keys;
            std::array<int, 3> counts{};
            std::vector<FleetCard*> visible;
            const wxString query = m_search->GetTextCtrl()->GetValue().Lower().Strip(wxString::both);
            for (const auto& p : m_printers) {
                const auto key = p.key();
                keys.insert(key);
                const auto status = connection_status(p);
                ++counts[0];
                counts[1] += status.printing;
                counts[2] += status.attention;
                auto& card = m_cards[key];
                if (!card) {
                    card = new FleetCard(m_scroll);
                    card->Bind(wxEVT_BUTTON, [this, key](wxCommandEvent& e) { e.Skip(); open_detail(key); });
                    layout_changed = true;
                }
                card->update(p, status, m_scale_cards);
                const bool matches = query.empty() || from_u8(p.name).Lower().Contains(query) ||
                    model_label(p).Lower().Contains(query) || from_u8(p.address).Lower().Contains(query);
                const bool show = matches && (m_filter == 0 || (m_filter == 1 ? status.printing : status.attention));
                if (show) visible.push_back(card);
                card->Show(show);
            }
            if (visible != m_visible_cards) {
                m_grid->Clear(false);
                for (auto* card : visible) m_grid->Add(card, 1, wxEXPAND);
                m_visible_cards = visible;
                layout_changed = true;
            }
            for (auto it = m_cards.begin(); it != m_cards.end();) {
                if (keys.count(it->first)) { ++it; continue; }
                it->second->Destroy();
                it = m_cards.erase(it);
                layout_changed = true;
            }
            const std::array<wxString, 3> labels{_L("All printers"), _L("Printing"), _L("Needs attention")};
            for (size_t i = 0; i < labels.size(); ++i) {
                auto* button = m_filters[i];
                const auto label = wxString::Format("%s  %d", labels[i], counts[i]);
                const auto style = i == m_filter ? ButtonStyle::Confirm : ButtonStyle::Regular;
                if (button->GetLabel() != label || button->GetStyle() != style || m_scale_cards) {
                    button->SetLabel(label); button->SetStyle(style, ButtonType::Compact);
                    layout_changed = true;
                }
            }
            m_scale_cards = false;
            if (visible.empty()) m_summary->SetLabel(m_printers.empty() ? _L("Add your first printer.") : _L("No matching printers."));
            if (m_summary->Show(visible.empty())) layout_changed = true;
            if (layout_changed) { m_fleet->Layout(); layout_cards(); }
        }
        static wxString credential_action(const PrinterFamily& family)
        {
            if (std::string_view(family.credential_label) == "API key") return _L("Update API key");
            if (std::string_view(family.credential_label) == "Check code") return _L("Update check code");
            return _L("Update access code");
        }
        void edit_code()
        {
            const auto p = selected();
            if (!p) return;
            const auto& family = printer_family(p->vendor);
            wxDialog dialog(this, wxID_ANY, credential_action(family));
            auto* form = new wxBoxSizer(wxVERTICAL);
            form->Add(new wxStaticText(&dialog, wxID_ANY, from_u8(p->name)), 0, wxALL, FromDIP(16));
            form->Add(new wxStaticText(&dialog, wxID_ANY, _(family.credential_label)), 0, wxLEFT | wxRIGHT, FromDIP(16));
            auto* input = new ::TextInput(&dialog, "", "", "", wxDefaultPosition, FromDIP(wxSize(280, -1)), wxTE_PASSWORD);
            auto* value = input->GetTextCtrl();
            value->SetName(_(family.credential_label));
            form->Add(input, 0, wxEXPAND | wxALL, FromDIP(16));
            auto* buttons = new DialogButtons(&dialog, {"Cancel", "Save"}, _L("Save"));
            auto* save = buttons->GetButtonFromID(wxID_SAVE);
            save->Enable(false);
            value->Bind(wxEVT_TEXT, [value, save, &family](wxCommandEvent& e) {
                e.Skip(); save->Enable(family.accepts_credential(boost::trim_copy(into_u8(value->GetValue()))));
            });
            if (family.credential_length)
                value->SetHint(wxString::Format(_L("%d characters"), int(family.credential_length)));
            save->Bind(wxEVT_BUTTON, [&dialog](wxCommandEvent&) { dialog.EndModal(wxID_SAVE); });
            buttons->GetCANCEL()->Bind(wxEVT_BUTTON, [&dialog](wxCommandEvent&) { dialog.EndModal(wxID_CANCEL); });
            form->Add(buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(16));
            dialog.SetSizerAndFit(form);
            dialog.CentreOnParent();
            wxGetApp().UpdateDlgDarkUI(&dialog);
            value->SetFocus();
            if (dialog.ShowModal() != wxID_SAVE) return;
            const auto change = saved_store().plan_edit(*p, *p, boost::trim_copy(into_u8(value->GetValue())));
            if (change.error != SavedPrinterEdit::Error::none) {
                show_error(this, _L("Could not save the new credential. Check the printer details."));
                return;
            }
            stop_inspecting(false);
            forget_web(p->key());
            apply_printer_edit(change, {change.destination, *p});
            printer_monitor().check_now(p->key());
            refresh(); inspect();
        }
        void apply_theme()
        {
            using Role = DesignSystem::ColorRole;
            const auto color = [](Role role) {
                return wxColour(DesignSystem::color_hex(role, wxGetApp().dark_mode()));
            };
            wxGetApp().UpdateDarkUIWin(this);
            SetBackgroundColour(color(Role::Bg));
            // A Button paints its rounded face over a rectangular native background.
            // Match that background to the containing panel, including after theme changes.
            for (wxWindow* panel : std::array<wxWindow*, 5>{m_fleet, m_scroll, m_detail, m_empty, m_controls}) {
                panel->SetBackgroundColour(GetBackgroundColour());
                for (wxWindow* child : panel->GetChildren())
                    if (auto* button = dynamic_cast<Button*>(child))
                        button->SetBackgroundColour(panel->GetBackgroundColour());
            }
            m_scale_cards = true;
            m_name->SetForegroundColour(color(Role::Ink));
            for (auto* label : {m_summary, m_info, m_plate_hint}) label->SetForegroundColour(color(Role::InkMuted));
            for (auto* label : {m_connection_detail, m_message}) label->SetForegroundColour(color(Role::Ink));
            Refresh();
        }
        void wrap_status()
        {
            const int width = m_detail->GetClientSize().x;
            if (width <= 0) return;
            m_connection_detail->Wrap(-1);
            m_connection_detail->Wrap(std::max(FromDIP(120), width - FromDIP(m_view->IsShown() ? 390 : 170)));
        }
        void layout_detail()
        {
            Layout();
            // Showing a child does not resize the detail page. Relayout its own
            // sizer so the view selector and previously hidden controls get space.
            wrap_status();
            m_detail->Layout();
            if (m_empty->IsShown()) m_empty->Layout();
            if (m_controls->IsShown()) m_controls->Layout();
        }
        std::optional<DiscoveredPrinter> selected() const
        {
            for (const auto& p : m_printers) if (p.key() == m_selected) return p;
            return std::nullopt;
        }
        // Shared-setup installations also have Orca's profile-specific Device tab.
        // Borrow its panel only for an open native detail, returning it before leaving.
        void show_monitor(bool show)
        {
            if (!m_shared_monitor) { m_monitor->Show(show); return; }
            if (show && !m_borrowed) {
                m_borrowed = m_monitor->ensure();
                if (!m_borrowed) return;
                m_monitor->GetSizer()->Detach(m_borrowed);
                m_borrowed->Reparent(m_controls);
                m_controls->GetSizer()->Add(m_borrowed, 1, wxEXPAND);
            }
            if (m_borrowed) m_borrowed->Show(show);
        }
        void stop_inspecting(bool restore_plate = true, bool forget_view = true)
        {
            show_monitor(false);
            if (m_borrowed) {
                m_controls->GetSizer()->Detach(m_borrowed);
                m_borrowed->Reparent(m_monitor);
                m_monitor->GetSizer()->Add(m_borrowed, 1, wxEXPAND);
                m_borrowed->Show(m_monitor->IsShownOnScreen());
                m_monitor->Layout();
                m_borrowed = nullptr;
            }
            m_view->Hide();
            if (m_web) m_web->Hide();
            if (forget_view) m_loaded.clear();
            auto& target = printer_control_target();
            if (!target.inspecting()) return;
            // Change the view while sidebar synchronization is still suppressed.
            // Retained sessions keep their own transports and telemetry.
            if (auto* dev = wxGetApp().getDeviceManager()) dev->set_selected_machine("");
            if (!restore_plate || wxGetApp().is_closing()) {
                target.stop();
                return;
            }
            target.restore_prepare([] {
                wxGetApp().switch_printer_agent();
                const auto id = wxGetApp().sidebar().printer_combox()->get_selected_dev_id();
                ensure_scanned_printer(scanned_printer_destination(id));
                if (auto* dev = wxGetApp().getDeviceManager(); dev && !id.empty()) {
                    const auto* machine = dev->get_selected_machine();
                    if (!machine || machine->get_dev_id() != id) dev->set_selected_machine(id);
                }
            });
        }
        void inspect()
        {
            if (!m_detail->IsShown() || !IsShownOnScreen() || m_adding) return;
            m_open_controls->Hide();
            if (m_open_elegoo != m_selected) m_open_elegoo.clear();
            const auto p = selected();
            if (!p) {
                stop_inspecting();
                m_empty->Show(); m_controls->Hide(); m_setup->Hide();
                m_message->SetLabel(_L("Add a printer, then select it to see its status and controls."));
                layout_detail();
                return;
            }
            const auto* preset = wxGetApp().preset_bundle->printers.find_preset(p->preset);
            if (!preset) {
                stop_inspecting();
                m_empty->Show(); m_controls->Hide(); m_setup->Hide();
                m_message->SetLabel(_L("Install this printer's profiles to use its controls."));
                layout_detail();
                return;
            }
            DynamicPrintConfig config = preset->config;
            apply_connection(*p, config);
            const auto agent_id = config.opt_string("printer_agent");
            const auto& family = printer_family(p->vendor);
            if (!cloud_printer(*p) && family.reports_lan_mode && (!p->local_control ||
                (discovered_printer_requires_code(*p) && saved_code(*p).empty()))) {
                stop_inspecting();
                m_empty->Show(); m_controls->Hide(); m_setup->Hide();
                m_message->SetLabel(p->local_control ? _L("Enter the printer's LAN access code in Edit printer to open its controls.") :
                    _L("Check that LAN-only mode is enabled on the printer, then scan again."));
                m_message->Wrap(-1); m_message->Wrap(FromDIP(440)); layout_detail(); return;
            }
            if (family.host_type == htElegooLink && config.opt_string("printer_model") == "Elegoo Centauri Carbon 2" &&
                saved_store().panel_serial(*p).empty()) {
                stop_inspecting();
                m_empty->Show(); m_controls->Hide(); m_setup->Hide();
                m_message->SetLabel(_L("Waiting for printer identification before opening its controls. Check the saved address and access code if it stays unavailable."));
                m_message->Wrap(-1); m_message->Wrap(FromDIP(440)); layout_detail(); return;
            }
            if (family.host_type == htElegooLink && m_open_elegoo != m_selected) {
                stop_inspecting();
                m_empty->Show(); m_controls->Hide(); m_setup->Hide(); m_open_controls->Show();
                m_message->SetLabel(_L("Open this printer's controls when you need them. Leaving this view stops its camera and control page."));
                m_message->Wrap(-1); m_message->Wrap(FromDIP(440)); layout_detail(); return;
            }
            const bool needs_bambu = agent_id == "bbl" && !NetworkAgent::is_network_module_loaded();
            const bool native = !needs_bambu && agent_id != "orca" && NetworkAgentFactory::is_printer_agent_registered(agent_id);
            const bool web = family.website != PrinterWebsite::none;
            if (needs_bambu || (!native && !web)) {
                stop_inspecting();
                m_empty->Show(); m_controls->Hide(); m_setup->Show(needs_bambu);
                m_message->SetLabel(needs_bambu ? _L("Set up Bambu connection support to see the camera and use printer controls.") :
                                               _L("Controls aren't available for this printer yet. You can still open its plate."));
                m_message->Wrap(FromDIP(440));
                layout_detail();
                return;
            }
            if (cloud_printer(*p) && (m_cloud.busy() || !m_cloud.printers.count(p->serial))) {
                stop_inspecting();
                m_controls->Hide(); m_empty->Show(); m_setup->Hide();
                m_message->SetLabel(m_cloud.busy() ? _L("Loading your Bambu printer…") :
                    m_cloud.fresh() ? _L("This printer is no longer on your Bambu account.") :
                    _L("Refresh the connection to load this printer from Bambu Cloud."));
                layout_detail();
                return;
            }
            // Display-name updates are not a transport or camera change.
            const std::string loaded = nlohmann::json{{"vendor", p->vendor}, {"address", p->address},
                {"port", p->port}, {"serial", p->serial}, {"preset", p->preset}, {"native", native},
                {"account", cloud_printer(*p) ? m_cloud.account : ""},
                {"code", cloud_printer(*p) ? "" : saved_code(*p)},
                {"panel_serial", family.host_type == htElegooLink ? saved_store().panel_serial(*p) : ""}}.dump();
            if (loaded == m_loaded && printer_control_target().inspecting()) return;
            const bool same_view = loaded == m_loaded;
            const int previous_view = same_view ? m_view->GetSelection() : 0;
            stop_inspecting(false, false);
            m_native = native;
            m_native_tabs = native ? int(family.native_views) : 0;
            printer_control_target().inspect(std::move(config), device_id(*p));
            if (native) {
                wxGetApp().switch_printer_agent();
                auto* agent = wxGetApp().getAgent();
                if (!agent || !agent->get_printer_agent() || agent->get_printer_agent()->get_agent_info().id != agent_id) {
                    stop_inspecting();
                    m_empty->Show(); m_controls->Hide(); m_setup->Hide();
                    m_message->SetLabel(_L("Could not open this printer's controls. Try reconnecting."));
                    layout_detail();
                    return;
                }
                if (!cloud_printer(*p)) ensure_scanned_printer(saved_printer_prefix + p->key());
                if (auto* dev = wxGetApp().getDeviceManager()) {
                    const auto id = device_id(*p);
                    if (cloud_printer(*p)) {
                        auto* machine = dev->inspect_bambu_account_printer(m_cloud.printers.at(id), m_cloud.account);
                        if (!machine ||
                            !dev->set_selected_machine(id) || dev->get_selected_machine() != machine) {
                            stop_inspecting();
                            m_empty->Show(); m_controls->Hide();
                            m_message->SetLabel(_L("Could not open this Bambu printer. Refresh the connection to try again."));
                            layout_detail(); return;
                        }
                    }
                    if (auto* obj = cloud_printer(*p) ? nullptr : dev->get_local_machine(id)) {
                        obj->set_dev_name(p->name);
                        obj->set_dev_ip(family.device_id == PrinterDeviceId::serial ? p->address : id);
                    }
                    if (!dev->get_selected_machine() || dev->get_selected_machine()->get_dev_id() != id) dev->set_selected_machine(id);
                }
                show_monitor(true);
                if (auto* panel = m_monitor->get()) {
                    if (!same_view) {
                        panel->set_default();
                        panel->get_status_panel()->Scroll(0, 0);
                    }
                    panel->update_all();
                }
            }
            m_web = nullptr;
            if (web) {
                const auto view = m_web_views.find(p->key());
                if (view != m_web_views.end()) m_web = view->second.first;
            }
            m_view->Clear();
            if (native) {
                m_view->Append(_L("Status and controls"));
                // The remaining native tabs use Bambu's storage/firmware/HMS
                // protocols. Other backends expose those operations on their website.
                for (const auto& label : {_L("Storage"), _L("Firmware"), _L("Troubleshooting")})
                    if (int(m_view->GetCount()) < m_native_tabs) m_view->Append(label);
            }
            if (web) m_view->Append(_L("Printer website"));
            m_view->SetSelection(previous_view < int(m_view->GetCount()) ? previous_view : 0);
            m_view->Show(m_view->GetCount() > 1);
            m_empty->Hide(); m_controls->Show();
            m_loaded = loaded;
            show_view();
            layout_detail();
        }
        void forget_web(const std::string& key)
        {
            const auto it = m_web_views.find(key);
            if (it == m_web_views.end()) return;
            if (m_web == it->second.first) m_web = nullptr;
            m_controls->GetSizer()->Detach(it->second.first);
            it->second.first->Destroy();
            m_web_views.erase(it);
        }
        void show_view()
        {
            const int choice = m_view->GetSelection();
            const bool website = !m_native || choice >= m_native_tabs;
            show_monitor(!website);
            if (m_web) m_web->Show(website);
            // Native monitoring must not open a hidden vendor website or camera.
            // Load it only when it is the view the user actually selected.
            if (website && printer_control_target().inspecting()) {
                if (const auto printer = selected()) {
                    auto& view = m_web_views[printer->key()];
                    if (!view.first) {
                        view.first = new PrinterWebView(m_controls);
                        m_controls->GetSizer()->Add(view.first, 1, wxEXPAND);
                        wxGetApp().UpdateDarkUIWin(view.first);
                    }
                    m_web = view.first;
                    m_web->Show();
                    if (view.second != m_loaded) {
                        // A copy: ElegooLink takes a mutable configuration.
                        DynamicPrintConfig config = *printer_control_target().config();
                        const auto website = printer_family(printer->vendor).website;
                        wxString url = from_u8(website == PrinterWebsite::print_host ?
                            ElegooLink::get_print_host_webui(&config) : "http://" +
                            (website == PrinterWebsite::device_id ? device_id(*printer) : printer->address));
                        m_web->load_url(url, from_u8(saved_code(*printer)), &config);
                        view.second = m_loaded;
                    }
                }
            }
            if (!website) {
                if (auto* panel = m_monitor->get(); panel && choice >= 0 && choice < int(panel->get_tabpanel()->GetPageCount()))
                    panel->get_tabpanel()->SetSelection(choice);
            }
            layout_detail();
        }
        void open_plate()
        {
            const auto p = selected();
            if (!p) return;
            auto* plater = wxGetApp().plater();
            const int choice = m_plate_choices->GetSelection();
            const int print_index = choice >= 0 && size_t(choice) < m_plate_print_indices.size() ? m_plate_print_indices[size_t(choice)] : -1;
            const int plate = plater ? plater->get_partplate_list().find_plate_by_print_index(print_index) : -1;
            if (!plater || plate < 0 || plater->is_background_process_slicing()) return;
            if (plater->get_partplate_list().get_plate(plate)->print_setup().destination != project_destination(*p)) return;
            stop_inspecting();
            if (plater->get_partplate_list().select_plate(plate) >= 0)
                wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
        }
        void edit()
        {
            auto p = selected();
            if (!p) return;
            wxDialog dialog(this, wxID_ANY, _L("Edit printer"));
            auto* sizer = new wxBoxSizer(wxVERTICAL);
            auto* fields = new wxFlexGridSizer(2, FromDIP(12), FromDIP(12));
            fields->AddGrowableCol(1);
            const auto field = [&](const wxString& label, const wxString& value, long style = 0) {
                fields->Add(new wxStaticText(&dialog, wxID_ANY, label), 0, wxALIGN_CENTER_VERTICAL);
                auto* input = new ::TextInput(&dialog, value, "", "", wxDefaultPosition, FromDIP(wxSize(270, -1)), style);
                auto* text = input->GetTextCtrl();
                text->SetName(label); fields->Add(input, 1, wxEXPAND); return text;
            };
            auto* name = field(_L("Printer name"), from_u8(p->name));
            fields->Add(new wxStaticText(&dialog, wxID_ANY, _L("Connection")), 0, wxALIGN_CENTER_VERTICAL);
            auto* connection = new ::ComboBox(&dialog, wxID_ANY, wxEmptyString, wxDefaultPosition,
                                                FromDIP(wxSize(270, -1)), 0, nullptr, wxCB_READONLY);
            const auto& families = printer_families();
            for (const auto& family : families) connection->Append(_(family.label));
            connection->SetName(_L("Connection"));
            connection->SetSelection(family_choice(p->vendor));
            fields->Add(connection, 1, wxEXPAND);
            auto* port = field(_L("Port (blank uses the default)"), p->port ? std::to_string(p->port) : "");
            bool port_edited = false;
            port->Bind(wxEVT_TEXT, [&port_edited](wxCommandEvent& event) { port_edited = true; event.Skip(); });
            connection->Bind(wxEVT_COMBOBOX, [port, connection, stored = printer_family(p->vendor).stored_port](wxCommandEvent&) {
                // Correcting an entry that stores its default port to Elegoo clears that default.
                if (stored && printer_families()[size_t(connection->GetSelection())].host_type == htElegooLink &&
                    port->GetValue() == wxString::Format("%u", stored))
                    port->ChangeValue("");
            });
            fields->Add(new wxStaticText(&dialog, wxID_ANY, _L("Printer and nozzle")), 0, wxALIGN_CENTER_VERTICAL);
            auto* nozzle = new ::ComboBox(&dialog, wxID_ANY, wxEmptyString, wxDefaultPosition,
                                           FromDIP(wxSize(270, -1)), 0, nullptr, wxCB_READONLY);
            std::vector<std::string> nozzle_presets;
            const auto* current_preset = wxGetApp().preset_bundle->printers.find_preset(p->preset);
            for (const auto& candidate : wxGetApp().preset_bundle->printers) {
                if (!current_preset || !candidate.is_system || candidate.is_default ||
                    candidate.config.opt_string("printer_model") != current_preset->config.opt_string("printer_model")) continue;
                nozzle->Append(from_u8(candidate.name)); nozzle_presets.push_back(candidate.name);
                if (candidate.name == p->preset) nozzle->SetSelection(int(nozzle_presets.size()) - 1);
            }
            nozzle->SetName(_L("Printer and nozzle"));
            nozzle->Enable(printer_family(p->vendor).explicit_nozzle && !nozzle_presets.empty());
            fields->Add(nozzle, 1, wxEXPAND);
            auto* serial = field(_L("Serial number"), from_u8(p->serial));
            auto* address = field(_L("IP address"), from_u8(p->address));
            auto* code = field(_(printer_family(p->vendor).credential_label), "", wxTE_PASSWORD);
            code->SetHint(_L("Leave blank to keep the saved code"));
            sizer->Add(fields, 0, wxEXPAND | wxALL, FromDIP(20));
            auto* error = new wxStaticText(&dialog, wxID_ANY, "");
            sizer->Add(error, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(20));
            sizer->Add(dialog.CreateButtonSizer(wxOK | wxCANCEL), 0, wxEXPAND | wxALL, FromDIP(20));
            dialog.FindWindow(wxID_OK)->SetLabel(_L("Save"));
            dialog.Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
                auto updated = *p;
                if (nozzle->GetSelection() >= 0) updated.preset = nozzle_presets[size_t(nozzle->GetSelection())];
                const bool nozzle_changed = updated.preset != p->preset;
                const auto* nozzle_preset = wxGetApp().preset_bundle->printers.find_preset(updated.preset);
                const auto* preset = wxGetApp().preset_bundle->printers.find_preset(p->preset);
                if (!change_discovered_printer_connection(updated, families[size_t(connection->GetSelection())].id,
                        preset ? preset->config.opt_string("printer_model") : "")) {
                    error->SetLabel(_L("Choose a Centauri Carbon profile before using the Elegoo connection.")); dialog.Layout(); return;
                }
                const auto port_text = boost::trim_copy(into_u8(port->GetValue()));
                const auto old_port = p->port ? std::to_string(p->port) : "";
                if (port_edited || port_text != old_port) {
                    unsigned long number = 0;
                    if (!port_text.empty() && (!from_u8(port_text).ToULong(&number) || number > 65535 || number == 0)) {
                        error->SetLabel(_L("Enter a port from 1 to 65535, or leave it blank.")); dialog.Layout(); return;
                    }
                    updated.port = unsigned(number);
                }
                updated.serial = boost::trim_copy(into_u8(serial->GetValue()));
                updated.name = boost::trim_copy(into_u8(name->GetValue()));
                updated.address = boost::trim_copy(into_u8(address->GetValue()));
                const auto new_code = boost::trim_copy(into_u8(code->GetValue()));
                auto& store = saved_store();
                const auto change = store.plan_edit(*p, updated, new_code);
                if (change.error != SavedPrinterEdit::Error::none) {
                    error->SetLabel(change.error == SavedPrinterEdit::Error::invalid ?
                        _L("Enter a printer name and valid IP address. Bambu access codes need 8 characters.") :
                        _L("A printer with this address is already saved."));
                    dialog.Layout(); return;
                }
                if (nozzle_changed && slicing_printer_plates(change.destination)) {
                    error->SetLabel(_L("Wait for slicing to finish, then change the nozzle.")); dialog.Layout(); return;
                }
                if (nozzle_changed) wxGetApp().plater()->take_snapshot(_u8L("Change printer nozzle"));
                stop_inspecting(false, false);
                if (change.reconnect) forget_web(p->key());
                PrinterPlateUpdate update{change.destination, updated, p->name};
                if (nozzle_changed && nozzle_preset) update.nozzle = nozzle_preset->config;
                apply_printer_edit(change, update);
                m_selected = updated.key();
                dialog.EndModal(wxID_OK);
            }, wxID_OK);
            dialog.SetSizerAndFit(sizer); dialog.CentreOnParent(); wxGetApp().UpdateDlgDarkUI(&dialog);
            dialog.ShowModal();
            refresh(); inspect();
        }
        void remove()
        {
            const auto p = selected();
            if (!p) return;
            const auto account = cloud_printer(*p) ? bambu_account() : std::string();
            RichMessageDialog confirm(this, format_wxstr(_L("Remove %1% from your printers? Its plates and models will stay in this project."), from_u8(p->name)),
                                    _L("Remove printer"), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION);
            confirm.SetYesNoLabels(_L("Remove"), _L("Keep printer"));
            if (confirm.ShowModal() != wxID_YES) return;
            if (cloud_printer(*p) && (account.empty() || account != bambu_account())) { show_fleet(); return; }
            const auto destination = project_destination(*p);
            stop_inspecting();
            if (cloud_printer(*p)) {
                wxGetApp().app_config->erase(cloud_section(account), p->serial);
                if (saved_store().find(destination)) {
                    wxGetApp().app_config->save();
                    show_fleet();
                    return;
                }
            } else {
                if (auto* agent = wxGetApp().getAgent()) agent->forget_printer_session(device_id(*p));
                forget_web(p->key());
                if (auto* dev = wxGetApp().getDeviceManager()) {
                    if (dev->get_selected_machine() && dev->get_selected_machine()->get_dev_id() == device_id(*p))
                        dev->set_selected_machine("");
                    dev->erase_local_machine(device_id(*p));
                }
                saved_store().remove(*p);
                printer_monitor().forget(p->key());
            }
            clear_printer_plates(*wxGetApp().plater(), destination);
            wxGetApp().plater()->set_plater_dirty(true);
            update_hidden_projects([destination](Plater& project) { return clear_printer_plates(project, destination); });
            wxGetApp().app_config->save();
            m_selected.clear();
            show_fleet();
        }
        void refresh()
        {
            m_cloud.poll();
            m_printers = fleet_printers();
            if (m_fleet->IsShown()) { refresh_cards(); return; }
            const auto p = selected();
            if (!p) { show_fleet(); return; }
            const auto& family = printer_family(p->vendor);
            m_code->Show(!cloud_printer(*p) && (family.credential != PrinterCredential::none || p->vendor == "octoprint" || !saved_code(*p).empty()));
            m_code->SetLabel(credential_action(family));
            m_name->SetLabelText(p ? from_u8(p->name) : _L("Select a printer"));
            m_name->SetToolTip(p ? from_u8(p->name) : wxString());
            m_info->SetLabelText(p ? model_label(*p) + "  ·  " + (cloud_printer(*p) ? _L("Bambu Cloud") : from_u8(p->address)) : "");
            m_info->SetToolTip(m_info->GetLabel());
            m_connection_detail->SetLabel(cloud_printer(*p) ? connection_status(*p).connection : printer_status_label(*p));
            m_connection_detail->SetToolTip(m_connection_detail->GetLabel());
            wrap_status();
            const auto indices = p ? device_plates(*p) : std::vector<int>();
            auto& plates = wxGetApp().plater()->get_partplate_list();
            const int previous = m_plate_choices->GetSelection();
            const int previous_print = previous >= 0 && size_t(previous) < m_plate_print_indices.size() ? m_plate_print_indices[size_t(previous)] : -1;
            std::vector<int> print_indices;
            for (const int index : indices) {
                int print_index = -1;
                plates.get_plate(index)->get_print(nullptr, nullptr, &print_index);
                print_indices.push_back(print_index);
            }
            bool plates_changed = indices != m_plate_indices || print_indices != m_plate_print_indices || indices.size() != m_plate_choices->GetCount();
            for (size_t i = 0; !plates_changed && i < indices.size(); ++i) {
                const auto* plate = plates.get_plate(indices[i]);
                const auto label = format_wxstr(_L("Plate %1% — %2%"), indices[i] + 1, from_u8(plate->get_plate_name()));
                plates_changed = m_plate_choices->GetString(unsigned(i)) != label;
            }
            if (plates_changed) {
                m_plate_choices->Clear();
                m_plate_indices = indices;
                m_plate_print_indices = print_indices;
                int choice = 0;
                for (size_t i = 0; i < indices.size(); ++i) {
                    const auto* plate = plates.get_plate(indices[i]);
                    m_plate_choices->Append(format_wxstr(_L("Plate %1% — %2%"), indices[i] + 1, from_u8(plate->get_plate_name())));
                    if (print_indices[i] == previous_print) choice = int(i);
                }
                if (!indices.empty()) m_plate_choices->SetSelection(choice);
            }
            m_plate_choices->Show(!indices.empty());
            m_plate_hint->Show(indices.empty());
            m_open->Show(!indices.empty());
            const bool busy = wxGetApp().plater()->is_background_process_slicing();
            m_plate_choices->Enable(!indices.empty() && !busy);
            m_open->Enable(p && !indices.empty() && !busy);
            m_open->SetToolTip(indices.empty() ? _L("Create a plate for this printer to begin preparing a job.") : _L("Open the selected plate in Prepare."));
            const auto* preset = p ? wxGetApp().preset_bundle->printers.find_preset(p->preset) : nullptr;
            m_new_plate->Enable(preset && preset->printer_technology() == ptFFF &&
                wxGetApp().preset_bundle->printers.get_edited_preset().printer_technology() == ptFFF && !busy);
            m_new_plate->SetToolTip(_L("Prepare another job for this printer."));
            m_reconnect->Enable(bool(p)); m_manage->Enable(bool(p)); m_setup->Hide();
            m_detail->Layout();
        }
    };
} // namespace

wxPanel* create_scanned_devices_page(wxWindow* parent, LazyPage<MonitorPanel>* monitor, bool shared_monitor)
{
    return new DevicesPage(parent, monitor, shared_monitor);
}

bool printer_uses_bambu_cloud(const std::string& id)
{
    if (id.empty()) return false;
    const auto account = bambu_account();
    return !account.empty() && wxGetApp().app_config->has(cloud_section(account), id);
}

bool printer_has_fleet_entry(const std::string& device_id)
{
    if (device_id.empty()) return false;
    const auto printers = fleet_printers();
    return std::any_of(printers.begin(), printers.end(), [&](const DiscoveredPrinter& p) { return saved_printer_device_id(p) == device_id; });
}

void open_printer_devices(PrinterDevicesAction action, const std::string& device_id)
{
    auto* frame = wxGetApp().mainframe;
    if (!frame) return;
    const auto* tab = frame->m_tabpanel->GetPageByName(saved_printer_fleet_tab) ? saved_printer_fleet_tab : TAB_ID_MONITOR;
    frame->select_tab(tab);
    auto* page = dynamic_cast<LazyPage<wxPanel>*>(frame->m_tabpanel->GetPageByName(tab));
    if (auto* devices = page ? dynamic_cast<DevicesPage*>(page->ensure()) : nullptr) {
        if (action == PrinterDevicesAction::add) devices->add_printer();
        else if (action == PrinterDevicesAction::plate_connection) devices->edit_plate_connection();
        else if (!device_id.empty()) devices->open_device(device_id);
        else devices->show_fleet();
    }
}
} // namespace Slic3r::GUI
