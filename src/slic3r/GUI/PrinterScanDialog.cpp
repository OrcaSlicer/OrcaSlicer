#include "PrinterScanDialog.hpp"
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
#include <wx/dataview.h>
#include <wx/listbase.h>
#include <wx/toplevel.h>
#include <wx/panel.h>
#include <wx/timer.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>
#include <wx/splitter.h>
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

std::string project_destination(const DiscoveredPrinter& printer) { return saved_store().destination(printer); }

std::optional<DiscoveredPrinter> saved_printer(const std::string& destination) { return saved_store().find(destination); }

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
    apply_saved_printer_connection(p, saved_code(p), config);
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
                                   machine->is_in_printing_pause(), machine->mc_print_percent};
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

bool status_available(SavedPrinterState state)
{
    return state == SavedPrinterState::available || state == SavedPrinterState::connected ||
        state == SavedPrinterState::printing;
}

wxString printer_status_label(const DiscoveredPrinter& p) { return status_label(printer_monitor().snapshot(p)); }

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

class PrinterScanDialog final : public DPIDialog
{
public:
    explicit PrinterScanDialog(wxWindow* parent)
        : DPIDialog(parent, wxID_ANY, _L("Add a printer"), wxDefaultPosition, wxDefaultSize,
                    wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
    {
        SetFont(wxGetApp().normal_font());
        auto* sizer = new wxBoxSizer(wxVERTICAL);
        m_status = new wxStaticText(this, wxID_ANY, _L("Searching your network…"));
        sizer->Add(m_status, 0, wxEXPAND | wxALL, FromDIP(16));
        m_list = new wxListView(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(640, 235)), wxLC_REPORT | wxLC_SINGLE_SEL);
        m_list->SetName(_L("Printers"));
        m_list->AppendColumn(_L("Printer"), wxLIST_FORMAT_LEFT, FromDIP(210));
        m_list->AppendColumn(_L("Model"), wxLIST_FORMAT_LEFT, FromDIP(170));
        m_list->AppendColumn(_L("Address"), wxLIST_FORMAT_LEFT, FromDIP(140));
        m_list->AppendColumn(_L("Status"), wxLIST_FORMAT_LEFT, FromDIP(100));
        sizer->Add(m_list, 1, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(16));

        auto* details = new wxFlexGridSizer(2, FromDIP(8), FromDIP(12));
        details->AddGrowableCol(1);
        details->Add(new wxStaticText(this, wxID_ANY, _L("Slice with")), 0, wxALIGN_CENTER_VERTICAL);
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
        m_rescan = new wxButton(this, wxID_ANY, _L("Scan again"));
        actions->Add(m_rescan, 0, wxRIGHT, FromDIP(8));
        auto* manual = new wxButton(this, wxID_ANY, _L("Add by address…"));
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
        m_presets->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { update_add(); });
        m_code->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { update_add(); });
        close->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_CANCEL); });
        manual->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { add_by_address(); });
        m_rescan->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { start_scan(); });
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
        m_printers = saved_printers();
        for (const auto& p : m_printers) append_row(p);
        select();
        start_scan();
    }
    ~PrinterScanDialog() override { m_scan.stop(); }

private:
    wxListView* m_list = nullptr;
    wxStaticText *m_status = nullptr, *m_hint = nullptr, *m_code_label = nullptr;
    ::ComboBox* m_presets = nullptr;
    wxTextCtrl* m_code = nullptr;
    wxButton *m_rescan = nullptr, *m_add = nullptr;
    std::vector<DiscoveredPrinter> m_printers;
    std::vector<std::string> m_preset_names;
    std::set<std::string> m_seen;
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
        if (row < 0) { m_presets->Disable(); m_code->Disable(); m_add->Disable(); return; }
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
        m_presets->Enable(!m_preset_names.empty());
        m_presets->SetSelection(selected);
        if (selected < 0) m_presets->SetLabel(_L("Choose printer and nozzle"));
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
                        discovered_printer_requires_code(p) && !has_code ? _L("Enter the code shown in the printer's Network settings. Choose the actual printer model and installed nozzle above.") :
                                                 _L("Choose the actual printer model and installed nozzle before adding."));
        m_hint->Wrap(FromDIP(640));
        Layout();
        update_add();
    }
    void update_add()
    {
        const long row = m_list->GetFirstSelected();
        if (row < 0) { m_add->Disable(); return; }
        const auto& p = m_printers[size_t(row)];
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
    if (!p.local_control || (discovered_printer_requires_code(p) && saved_code(p).empty() && !family.accepts_credential(code))) {
        update_add();
        return;
    }
    // Any device can answer with a saved printer's serial, and a typed address can
    // be mistaken. Saved details go to another address only when the user confirms it.
    if (const auto pending = saved_store().pending_address(p)) {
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
        const auto saved = saved_store().add(p, code);
        if (saved.reconnect) printer_monitor().forget(p.key());
        wxGetApp().app_config->save();
        auto& plates = plater->get_partplate_list();
        for (const int index : device_plates(p))
            plates.get_plate(index)->print_setup().destination_name = p.name;
        if (plates.get_curr_plate_index() == own_plate)
            plater->editing().load();
        else
            plates.select_plate(own_plate);
        plater->set_plater_dirty(true);
        update_hidden_projects(PrinterPlateUpdate{saved.destination, p});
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
    const auto saved = saved_store().add(p, code);
    if (saved.reconnect) printer_monitor().forget(p.key());
    plater->editing().assign_destination(saved.destination, p.name);
    plater->get_partplate_list().get_curr_plate()->set_plate_name(p.name);
    plater->set_plater_dirty(true);
    update_hidden_projects(PrinterPlateUpdate{saved.destination, p});
    wxGetApp().app_config->save();
    m_printers[size_t(row)] = p;
    m_list->SetItem(row, 3, _L("Added"));
    select();
    m_hint->SetLabel(_L("Added. Its plate is ready. You can add another printer."));
    keep_open_after_add();
}
} // namespace

void show_printer_scan(wxWindow* parent)
{
    PrinterScanDialog dialog(parent);
    dialog.ShowModal();
}

std::vector<SavedPrinterChoice> saved_printer_choices()
{
    std::vector<SavedPrinterChoice> result;
    for (const auto& p : saved_printers())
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
    return plate_send_target(destination, saved_store());
}

SavedPrinterStatus saved_printer_status(const std::string& destination)
{
    const auto printer = saved_printer(destination);
    if (!printer) return {into_u8(_L("Offline")), SavedPrinterStatus::Connection::disconnected};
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
    // Reusing the same device retains edited settings when its model and nozzle still match.
    // An explicit choice of that device also repairs a plate carrying another printer's preset.
    const auto& active_config = bundle.printers.get_edited_preset().config;
    const bool different_setup = !same_printer_setup(active_config, preset->config);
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
    return saved_store().destination_for_device(id);
}

bool select_saved_printer_in_devices(const std::string& id)
{
    for (const auto& p : saved_printers())
        if (device_id(p) == id) {
            saved_store().select(p.key());
            return true;
        }
    return false;
}

std::string restore_scanned_printer(const std::string& destination, DynamicPrintConfig& config)
{
    if (auto p = saved_printer(destination)) apply_connection(*p, config);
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
    if (!family || family->device_id != PrinterDeviceId::serial || !devices) return;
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

wxPanel* create_scanned_devices_page(wxWindow* parent, LazyPage<MonitorPanel>* monitor)
{
    class DevicesPage final : public wxPanel {
        wxDataViewListCtrl* m_list;
        wxPanel* m_sidebar;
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
        PrinterWebView* m_web = nullptr;
        wxTimer m_timer;
        std::vector<DiscoveredPrinter> m_printers;
        std::string m_selected, m_loaded, m_open_elegoo;
        bool m_refreshing = false;
        bool m_adding = false;
    public:
        DevicesPage(wxWindow* parent, LazyPage<MonitorPanel>* monitor)
            : wxPanel(parent), m_monitor(monitor), m_timer(this)
        {
            SetFont(wxGetApp().normal_font());
            auto* splitter = new wxSplitterWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                                                  wxSP_LIVE_UPDATE | wxBORDER_NONE);
            splitter->SetMinimumPaneSize(FromDIP(260));
            splitter->SetSashGravity(0);
            auto* sidebar = m_sidebar = new wxPanel(splitter);
            auto* left = new wxBoxSizer(wxVERTICAL);
            auto* title = new wxStaticText(sidebar, wxID_ANY, _L("Printers"));
            title->SetFont(DesignSystem::font(DesignSystem::TypeStyle::Title));
            left->Add(title, 0, wxALL, FromDIP(16));
            auto* add = m_add = new Button(sidebar, _L("Add printer…"));
            add->SetStyle(ButtonStyle::Regular, ButtonType::Window);
            left->Add(add, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(16));
            m_list = new wxDataViewListCtrl(sidebar, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                                            wxDV_SINGLE | wxBORDER_NONE);
            m_list->SetName(_L("Saved printers"));
            m_list->AppendTextColumn(_L("Printer"), wxDATAVIEW_CELL_INERT, FromDIP(180), wxALIGN_LEFT, 0);
            m_list->AppendTextColumn(_L("Status"), wxDATAVIEW_CELL_INERT, FromDIP(120), wxALIGN_LEFT, 0);
            m_list->SetRowHeight(FromDIP(40));
            m_list->Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
                const int width = std::max(FromDIP(120), m_list->GetClientSize().x - FromDIP(136));
                if (m_list->GetColumn(0)->GetWidth() != width) m_list->GetColumn(0)->SetWidth(width);
                event.Skip();
            });
            m_list->Bind(wxEVT_MOTION, [this](wxMouseEvent& event) {
                wxDataViewItem item;
                wxDataViewColumn* column = nullptr;
                m_list->HitTest(event.GetPosition(), item, column);
                const int row = m_list->ItemToRow(item);
                if (row >= 0 && size_t(row) < m_printers.size())
                    m_list->SetToolTip(from_u8(m_printers[size_t(row)].name) + "\n" + printer_status_label(m_printers[size_t(row)]));
                else m_list->UnsetToolTip();
                event.Skip();
            });
            left->Add(m_list, 1, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(8));
            m_summary = new wxStaticText(sidebar, wxID_ANY, "");
            m_summary->SetFont(DesignSystem::font(DesignSystem::TypeStyle::Caption));
            left->Add(m_summary, 0, wxALL, FromDIP(16));
            sidebar->SetSizer(left);

            auto* detail = m_detail = new wxPanel(splitter);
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
            m_manage = new Button(detail, _L("Manage printer…"));
            m_manage->SetStyle(ButtonStyle::Regular, ButtonType::Window);
            heading->Add(m_manage, 0, wxALIGN_TOP);
            right->Add(heading, 0, wxEXPAND | wxALL, FromDIP(20));
            m_connection_detail = new wxStaticText(detail, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxST_NO_AUTORESIZE);
            m_connection_detail->SetName(_L("Connection status"));
            auto* actions = new wxBoxSizer(wxHORIZONTAL);
            actions->Add(m_connection_detail, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));
            m_reconnect = new Button(detail, _L("Reconnect"));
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
            m_monitor->Reparent(m_controls);
            controls->Add(m_monitor, 1, wxEXPAND);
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
            splitter->SplitVertically(sidebar, detail, FromDIP(320));
            auto* sizer = new wxBoxSizer(wxVERTICAL);
            sizer->Add(splitter, 1, wxEXPAND);
            SetSizer(sizer);

            add->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) {
                event.Skip();
                m_adding = true;
                stop_inspecting();
                show_printer_scan(this);
                m_adding = false;
                m_selected = saved_store().last_selected();
                refresh();
                inspect();
            });
            m_reconnect->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) {
                event.Skip();
                if (const auto p = selected()) {
                    if (auto* agent = wxGetApp().getAgent()) agent->forget_printer_session(device_id(*p));
                    printer_monitor().check_now(p->key());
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
                menu.Append(wxID_EDIT, _L("Edit printer…"));
                menu.AppendSeparator();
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
            m_list->Bind(wxEVT_DATAVIEW_SELECTION_CHANGED, [this](wxDataViewEvent&) {
                const int row = m_list->GetSelectedRow();
                if (m_refreshing || row < 0 || size_t(row) >= m_printers.size()) return;
                m_selected = m_printers[size_t(row)].key();
                saved_store().select(m_selected);
                inspect();
                refresh();
            });
            Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
                refresh();
                if (IsShownOnScreen()) inspect();
            });
            Bind(wxEVT_DPI_CHANGED, [this](wxDPIChangedEvent& event) {
                for (auto* button : {m_add, m_open, m_new_plate, m_open_controls, m_reconnect, m_manage, m_setup})
                    button->Rescale();
                m_list->SetRowHeight(FromDIP(40));
                m_list->GetColumn(1)->SetWidth(FromDIP(120));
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
            m_selected = saved_store().last_selected();
            apply_theme();
            m_timer.Start(1000);
            refresh();
        }
        ~DevicesPage() override { m_timer.Stop(); printer_control_target().stop(); }
        bool Show(bool show = true) override
        {
            const bool changed = wxPanel::Show(show);
            // Another view, such as a sent print, may have chosen the printer to show.
            if (show) { m_selected = saved_store().last_selected(); refresh(); inspect(); }
            else { m_open_elegoo.clear(); stop_inspecting(true, false); m_controls->Hide(); }
            return changed;
        }
    private:
        void apply_theme()
        {
            using Role = DesignSystem::ColorRole;
            const auto color = [](Role role) {
                return wxColour(DesignSystem::color_hex(role, wxGetApp().dark_mode()));
            };
            wxGetApp().UpdateDarkUIWin(this);
            SetBackgroundColour(color(Role::Bg));
            m_sidebar->SetBackgroundColour(color(Role::Surface));
            for (auto* panel : {m_detail, m_empty, m_controls}) panel->SetBackgroundColour(color(Role::Bg));
            wxGetApp().UpdateDVCDarkUI(m_list);
            m_list->SetBackgroundColour(color(Role::Surface));
            m_list->SetForegroundColour(color(Role::Ink));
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
            // Showing a child doesn't resize the splitter pane. Relayout its own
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
        void stop_inspecting(bool restore_plate = true, bool forget_view = true)
        {
            m_monitor->Hide();
            m_view->Hide();
            if (m_web) m_web->Hide();
            if (forget_view) m_loaded.clear();
            auto& target = printer_control_target();
            if (!target.inspecting()) return;
            // Change the view while sidebar synchronization is still suppressed.
            // Retained sessions keep their own transports and telemetry.
            if (auto* dev = wxGetApp().getDeviceManager()) dev->set_selected_machine("");
            target.stop();
            if (!restore_plate || wxGetApp().is_closing()) return;
            wxGetApp().switch_printer_agent();
            const auto id = wxGetApp().sidebar().printer_combox()->get_selected_dev_id();
            const auto destination = scanned_printer_destination(id);
            ensure_scanned_printer(destination);
            if (auto* dev = wxGetApp().getDeviceManager()) {
                if (id.empty() || (dev->get_selected_machine() && dev->get_selected_machine()->get_dev_id() == id)) return;
                dev->set_selected_machine(id);
            }
        }
        void inspect()
        {
            if (!IsShownOnScreen() || m_adding) return;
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
            if (family.reports_lan_mode && (!p->local_control ||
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
            // Display-name updates are not a transport or camera change.
            const std::string loaded = nlohmann::json{{"vendor", p->vendor}, {"address", p->address},
                {"port", p->port}, {"serial", p->serial}, {"preset", p->preset}, {"native", native},
                {"code", saved_code(*p)},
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
                ensure_scanned_printer(saved_printer_prefix + p->key());
                if (auto* dev = wxGetApp().getDeviceManager()) {
                    const auto id = device_id(*p);
                    if (auto* obj = dev->get_local_machine(id)) {
                        obj->set_dev_name(p->name);
                        obj->set_dev_ip(family.device_id == PrinterDeviceId::serial ? p->address : id);
                    }
                    if (!dev->get_selected_machine() || dev->get_selected_machine()->get_dev_id() != id) dev->set_selected_machine(id);
                }
                m_monitor->Show();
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
            m_monitor->Show(!website);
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
            RichMessageDialog confirm(this, format_wxstr(_L("Remove %1% from your printers? Its plates and models will stay in this project."), from_u8(p->name)),
                                    _L("Remove printer"), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION);
            confirm.SetYesNoLabels(_L("Remove"), _L("Keep printer"));
            if (confirm.ShowModal() != wxID_YES) return;
            stop_inspecting(false);
            if (auto* agent = wxGetApp().getAgent()) agent->forget_printer_session(device_id(*p));
            forget_web(p->key());
            if (auto* dev = wxGetApp().getDeviceManager()) {
                if (dev->get_selected_machine() && dev->get_selected_machine()->get_dev_id() == device_id(*p))
                    dev->set_selected_machine("");
                dev->erase_local_machine(device_id(*p));
            }
            const auto destination = saved_store().remove(*p);
            printer_monitor().forget(p->key());
            clear_printer_plates(*wxGetApp().plater(), destination);
            wxGetApp().plater()->set_plater_dirty(true);
            update_hidden_projects([destination](Plater& project) { return clear_printer_plates(project, destination); });
            wxGetApp().app_config->save();
            m_selected.clear();
            refresh(); inspect();
        }
        void refresh()
        {
            const auto printers = saved_printers();
            bool changed = printers.size() != m_printers.size();
            if (!changed) for (size_t i = 0; i < printers.size(); ++i) if (printers[i].key() != m_printers[i].key()) changed = true;
            m_refreshing = true;
            if (changed) m_list->DeleteAllItems();
            m_printers = printers;
            if (!selected() && !printers.empty()) m_selected = printers.front().key();
            int available = 0;
            for (size_t i = 0; i < printers.size(); ++i) {
                const auto& p = printers[i];
                const auto name = from_u8(p.name);
                const auto snapshot = printer_monitor().snapshot(p);
                const auto status = status_label(snapshot, true);
                if (status_available(snapshot.state)) ++available;
                if (changed) {
                    wxVector<wxVariant> values;
                    values.push_back(wxVariant(name));
                    values.push_back(wxVariant(status));
                    m_list->AppendItem(values);
                } else {
                    if (m_list->GetTextValue(unsigned(i), 0) != name) m_list->SetTextValue(name, unsigned(i), 0);
                    if (m_list->GetTextValue(unsigned(i), 1) != status) m_list->SetTextValue(status, unsigned(i), 1);
                }
                if (p.key() == m_selected && m_list->GetSelectedRow() != int(i)) m_list->SelectRow(unsigned(i));
            }
            m_refreshing = false;
            m_summary->SetLabel(printers.empty() ? _L("Your printers will appear here.") : wxString::Format(_L("%d of %d available"), available, int(printers.size())));
            const auto p = selected();
            m_name->SetLabelText(p ? from_u8(p->name) : _L("Select a printer"));
            m_name->SetToolTip(p ? from_u8(p->name) : wxString());
            m_info->SetLabelText(p ? model_label(*p) + "  ·  " + from_u8(p->address) : "");
            m_info->SetToolTip(m_info->GetLabel());
            m_connection_detail->SetLabel(p ? printer_status_label(*p) : "");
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
    return new DevicesPage(parent, monitor);
}
} // namespace Slic3r::GUI
