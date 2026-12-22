#include "PluginCalibrationBridge.hpp"

#include "CalibrationPluginDialog.hpp"
#include "CalibrationRegistry.hpp"
#include "PrinterCalibrationPluginWizard.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "MsgDialog.hpp"
#include "Plater.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/plugin/PluginManager.hpp"
#include "slic3r/plugin/PluginAuditManager.hpp"
#include "slic3r/plugin/PythonInterpreter.hpp"
#include "slic3r/plugin/PythonPluginInterface.hpp"
#include "slic3r/plugin/host/PluginHostUi.hpp"
#include "slic3r/plugin/PluginJsonPy.hpp"
#include "slic3r/plugin/pluginTypes/calibration/CalibrationPluginCapability.hpp"
#include "slic3r/plugin/pluginTypes/calibration/CalibrationPluginParameters.hpp"

#include <atomic>
#include <boost/log/trivial.hpp>
#include <slic3r/GUI/Operations/Outcome.hpp>
#include <slic3r/GUI/CalibrationInterface.hpp>
#include <libslic3r/Config.hpp>
#include <functional>
#include <libslic3r/calib.hpp>
#include <wx/app.h>
#include <wx/defs.h>
#include <wx/thread.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {
namespace {

// One selected plugin calibration. It stores the registration identity (entry handle when the caller
// has one) and the non-owning identity of the materialized capability the entry was created for. It
// never stores the Python object; every resolution, admission and call re-resolves it through
// PluginManager and verifies this exact instance id, so a same-named replacement is never substituted.
struct PluginCalibrationTarget
{
    std::string           id;
    std::string           plugin_key;
    std::string           capability_name;
    std::uint64_t         instance_id{0};
    CalibrationEntryHandle entry;
};

std::string plugin_calibration_unavailable_error()
{
    return _u8L("The calibration plugin is unavailable, disabled, or was replaced. Open the calibration again.");
}

bool json_depth_within(const nlohmann::json& value, int remaining)
{
    if (remaining <= 0)
        return false;
    if (value.is_array()) {
        for (const nlohmann::json& item : value)
            if (!json_depth_within(item, remaining - 1))
                return false;
    } else if (value.is_object()) {
        for (auto it = value.begin(); it != value.end(); ++it)
            if (!json_depth_within(it.value(), remaining - 1))
                return false;
    }
    return true;
}

bool json_numbers_finite(const nlohmann::json& value)
{
    if (value.is_number_float())
        return std::isfinite(value.get<double>());
    if (value.is_array()) {
        for (const nlohmann::json& item : value)
            if (!json_numbers_finite(item))
                return false;
    } else if (value.is_object()) {
        for (auto it = value.begin(); it != value.end(); ++it)
            if (!json_numbers_finite(it.value()))
                return false;
    }
    return true;
}

bool json_min_encoded_size_within(const nlohmann::json& value, std::size_t limit, std::size_t& used)
{
    const auto add = [limit, &used](std::size_t bytes) {
        if (bytes > limit || used > limit - bytes)
            return false;
        used += bytes;
        return true;
    };
    switch (value.type()) {
    case nlohmann::json::value_t::null: return add(4);
    case nlohmann::json::value_t::boolean: return add(value.get<bool>() ? 4 : 5);
    case nlohmann::json::value_t::number_integer:
    case nlohmann::json::value_t::number_unsigned:
    case nlohmann::json::value_t::number_float: return add(1);
    case nlohmann::json::value_t::string: return add(value.get_ref<const std::string&>().size() + 2);
    case nlohmann::json::value_t::array: {
        if (!add(2))
            return false;
        bool first = true;
        for (const nlohmann::json& item : value) {
            if (!first && !add(1))
                return false;
            first = false;
            if (!json_min_encoded_size_within(item, limit, used))
                return false;
        }
        return true;
    }
    case nlohmann::json::value_t::object: {
        if (!add(2))
            return false;
        bool first = true;
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (!first && !add(1))
                return false;
            first = false;
            if (!add(it.key().size() + 3)) // quotes and colon
                return false;
            if (!json_min_encoded_size_within(it.value(), limit, used))
                return false;
        }
        return true;
    }
    default: return false;
    }
}

// A short-lived lease protecting one Python metadata or preparation hook from plugin teardown.
// The lease is acquired under PluginManager's lock with a capability instance check and released
// after the hook returns; no Python is called while that lock is held.
class ScopedCapabilityHook
{
public:
    ScopedCapabilityHook() = default;
    explicit ScopedCapabilityHook(PluginManager::CapabilityHookLease lease) : m_lease(std::move(lease))
    {
        if (PythonInterpreter::instance().is_initialized())
            m_runtime_lease.emplace(PythonInterpreter::instance().acquire_runtime_lease());
    }
    ~ScopedCapabilityHook() { release(); }

    ScopedCapabilityHook(const ScopedCapabilityHook&)            = delete;
    ScopedCapabilityHook& operator=(const ScopedCapabilityHook&) = delete;
    ScopedCapabilityHook(ScopedCapabilityHook&& other) noexcept
        : m_lease(std::move(other.m_lease)), m_runtime_lease(std::move(other.m_runtime_lease))
    {
        other.m_lease.reset();
    }
    ScopedCapabilityHook& operator=(ScopedCapabilityHook&& other) noexcept
    {
        if (this != &other) {
            release();
            m_lease         = std::move(other.m_lease);
            m_runtime_lease = std::move(other.m_runtime_lease);
            other.m_lease.reset();
        }
        return *this;
    }

    explicit operator bool() const { return m_lease && m_lease->capability != nullptr; }

    template<class T> std::shared_ptr<T> as() const
    {
        return m_lease ? std::dynamic_pointer_cast<T>(m_lease->capability) : nullptr;
    }

private:
    void release()
    {
        if (m_lease) {
            PluginManager::instance().end_capability_hook(*m_lease);
            m_lease.reset();
        }
        m_runtime_lease.reset();
    }

    std::optional<PluginManager::CapabilityHookLease> m_lease;
    std::optional<PythonRuntimeLease>                 m_runtime_lease;
};

std::optional<ScopedCapabilityHook> begin_target_hook(const PluginCalibrationTarget& target, std::string& error)
{
    error.clear();
    if (target.instance_id == 0 || target.plugin_key.empty() || target.capability_name.empty()) {
        error = plugin_calibration_unavailable_error();
        return std::nullopt;
    }
    auto lease = PluginManager::instance().begin_capability_hook(
        PluginCapabilityId{PluginCapabilityType::Calibration, target.capability_name, target.plugin_key},
        target.instance_id);
    if (!lease) {
        error = plugin_calibration_unavailable_error();
        return std::nullopt;
    }
    ScopedCapabilityHook hook(std::move(*lease));
    if (!hook.as<CalibrationPluginCapability>()) {
        error = plugin_calibration_unavailable_error();
        return std::nullopt;
    }
    return hook;
}

class PluginCalibrationAdapter;
bool                      target_from_entry(const CalibrationEntryHandle& entry, PluginCalibrationTarget& target, std::string& error);
bool                      show_plugin_calibration_target(wxWindow* parent, Plater& plater, const PluginCalibrationTarget& target);
CalibrationPrepareOutcome prepare_plugin_calibration_target(const PluginCalibrationTarget& target, Plater& plater,
                                                             const Calib_Params& params, Ops::Prompts prompts);

// The ProjectCalibration a plugin registry entry holds. It stores only the plugin key, capability
// name and the instance id the entry was registered for: every call resolves that exact enabled
// capability again through PluginManager, so the registry never keeps a Python capability alive
// across an unload and a retained entry never redirects to a replacement capability.
class PluginCalibrationAdapter final : public ProjectCalibration
{
public:
    PluginCalibrationAdapter(std::string plugin_key, std::string capability_name, std::uint64_t instance_id)
        : m_plugin_key(std::move(plugin_key)), m_capability_name(std::move(capability_name)), m_instance_id(instance_id),
          m_id("plugin:" + m_plugin_key + "/" + m_capability_name)
    {}

    std::string_view id() const override { return m_id; }
    std::string_view provider() const override { return m_plugin_key; }
    bool             supports_mode(CalibMode) const override { return false; }
    std::uint64_t    instance_id() const { return m_instance_id; }

    PluginCalibrationTarget target(const CalibrationEntryHandle& entry = {}) const
    {
        PluginCalibrationTarget result;
        result.id              = m_id;
        result.plugin_key      = m_plugin_key;
        result.capability_name = m_capability_name;
        result.instance_id     = m_instance_id;
        result.entry           = entry;
        return result;
    }

    Calib_Params default_params(CalibMode mode, const DynamicPrintConfig& printer, bool bowden) const override
    {
        std::string error;
        if (const auto hook = begin_target_hook(target(), error))
            if (const auto capability = hook->as<CalibrationPluginCapability>())
                return capability->default_params(mode, printer, bowden);
        return Calib_Params{};
    }

    CalibParamsError check(const Calib_Params& params, const DynamicPrintConfig& printer) const override
    {
        std::string error;
        if (const auto hook = begin_target_hook(target(), error))
            if (const auto capability = hook->as<CalibrationPluginCapability>())
                return capability->check(params, printer);
        // An entry that outlives its capability must not validate anything as acceptable.
        return CalibParamsError::Range;
    }

    CalibrationPrepareOutcome prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override
    {
        return prepare_plugin_calibration_target(target(), plater, params, prompts);
    }

    bool open_ui(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry,
                 wxWeakRef<wxDialog>* cached_dialog) const override
    {
        (void) cached_dialog;
        if (plater == nullptr || !wxIsMainThread())
            return false;
        if (entry != nullptr && entry->calibration.get() != this)
            return false;
        // The host dialog resolves the exact capability instance itself and reports an unavailable,
        // disabled or replaced plugin, so this adapter does not hold one across the modal loop.
        return show_plugin_calibration_target(parent, *plater, target(entry));
    }

private:
    std::string    m_plugin_key;
    std::string    m_capability_name;
    std::uint64_t  m_instance_id{0};
    std::string    m_id;
};

std::uint64_t next_printer_calibration_registration_token()
{
    static std::atomic<std::uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

// The PrinterCalibration a printer calibration plugin entry holds. Like the desktop adapter it
// stores only identity, plus a unique per-registration token so a disabled/re-enabled or replaced
// registration cannot be addressed by a retained page. create_page() builds a host-owned wizard
// that resolves the exact capability only when it needs Python; no Python object is stored here.
class PluginPrinterCalibrationAdapter final : public PrinterCalibration
{
public:
    PluginPrinterCalibrationAdapter(std::string plugin_key, std::string capability_name, std::uint64_t instance_id)
        : m_plugin_key(std::move(plugin_key)), m_capability_name(std::move(capability_name)), m_instance_id(instance_id),
          m_registration_token(next_printer_calibration_registration_token()),
          m_id("plugin:" + m_plugin_key + "/" + m_capability_name)
    {}

    std::string_view id() const override { return m_id; }
    std::string_view provider() const override { return m_plugin_key; }

    CalibrationWizard* create_page(wxWindow* parent) const override
    {
        return new PrinterCalibrationPluginWizard(parent, target());
    }

    PrinterCalibrationPluginTarget target() const
    {
        PrinterCalibrationPluginTarget result;
        result.id                 = m_id;
        result.plugin_key         = m_plugin_key;
        result.capability_name    = m_capability_name;
        result.instance_id        = m_instance_id;
        result.registration_token = m_registration_token;
        return result;
    }

    const std::string& plugin_key() const { return m_plugin_key; }
    const std::string& capability_name() const { return m_capability_name; }
    std::uint64_t      instance_id() const { return m_instance_id; }
    std::uint64_t      registration_token() const { return m_registration_token; }

private:
    std::string   m_plugin_key;
    std::string   m_capability_name;
    std::uint64_t m_instance_id{0};
    std::uint64_t m_registration_token{0};
    std::string   m_id;
};

bool is_plugin_project_calibration_entry(const CalibrationEntryHandle& entry)
{
    return entry != nullptr && entry->calibration != nullptr &&
           dynamic_cast<const PluginCalibrationAdapter*>(entry->calibration.get()) != nullptr;
}

bool is_plugin_printer_calibration_entry(const CalibrationEntryHandle& entry)
{
    return entry != nullptr && entry->printer_calibration != nullptr &&
           dynamic_cast<const PluginPrinterCalibrationAdapter*>(entry->printer_calibration.get()) != nullptr;
}

bool is_plugin_calibration_entry(const CalibrationEntryHandle& entry)
{
    return is_plugin_project_calibration_entry(entry) || is_plugin_printer_calibration_entry(entry);
}

std::string printer_calibration_unavailable_error()
{
    return _u8L("The printer calibration plugin is unavailable, disabled, or was replaced. Open the calibration tab again.");
}

bool resolve_registered_printer_target(const PrinterCalibrationPluginTarget& target, std::string& error)
{
    error.clear();
    if (target.id.empty() || target.plugin_key.empty() || target.capability_name.empty() || target.instance_id == 0 ||
        target.registration_token == 0) {
        error = printer_calibration_unavailable_error();
        return false;
    }
    const CalibrationEntryHandle entry = calibration_registry().find(target.id);
    const auto* adapter = entry != nullptr ? dynamic_cast<const PluginPrinterCalibrationAdapter*>(entry->printer_calibration.get()) :
                                             nullptr;
    if (adapter == nullptr) {
        error = printer_calibration_unavailable_error();
        return false;
    }
    if (adapter->plugin_key() != target.plugin_key || adapter->capability_name() != target.capability_name ||
        adapter->instance_id() != target.instance_id || adapter->registration_token() != target.registration_token) {
        error = _u8L("The printer calibration registration changed. Reopen the calibration tab.");
        return false;
    }
    return true;
}

std::optional<ScopedCapabilityHook> begin_printer_capability_hook(const PrinterCalibrationPluginTarget& target, std::string& error)
{
    error.clear();
    if (target.instance_id == 0 || target.plugin_key.empty() || target.capability_name.empty()) {
        error = printer_calibration_unavailable_error();
        return std::nullopt;
    }
    auto lease = PluginManager::instance().begin_capability_hook(
        PluginCapabilityId{PluginCapabilityType::Calibration, target.capability_name, target.plugin_key},
        target.instance_id);
    if (!lease) {
        error = printer_calibration_unavailable_error();
        return std::nullopt;
    }
    ScopedCapabilityHook hook(std::move(*lease));
    if (!hook.as<PrinterCalibrationPluginCapability>()) {
        error = printer_calibration_unavailable_error();
        return std::nullopt;
    }
    return hook;
}

bool target_from_entry(const CalibrationEntryHandle& entry, PluginCalibrationTarget& target, std::string& error)
{
    error.clear();
    if (entry == nullptr) {
        error = _u8L("The selected calibration is not registered.");
        return false;
    }
    if (entry->calibration == nullptr) {
        error = _u8L("The selected calibration is not a plugin calibration.");
        return false;
    }
    const auto* adapter = dynamic_cast<const PluginCalibrationAdapter*>(entry->calibration.get());
    if (adapter == nullptr) {
        error = _u8L("The selected calibration is not a plugin calibration.");
        return false;
    }
    target = adapter->target(entry);
    return true;
}

bool resolve_registered_target(const std::string& id, PluginCalibrationTarget& target, std::string& error)
{
    error.clear();
    if (id.empty()) {
        error = _u8L("The calibration identity is invalid.");
        return false;
    }
    const CalibrationEntryHandle entry = calibration_registry().find(id);
    if (entry == nullptr) {
        error = _u8L("The plugin calibration is not registered. Refresh the plugins or choose one from calibration_plugin_list.");
        return false;
    }
    return target_from_entry(entry, target, error);
}

const DynamicPrintConfig& edited_printer_config()
{
    static const DynamicPrintConfig empty;
    GUI_App* app = dynamic_cast<GUI_App*>(wxTheApp);
    if (app == nullptr || app->preset_bundle == nullptr)
        return empty;
    return app->preset_bundle->printers.get_edited_preset().config;
}


struct CalibrationRun
{
    PluginCalibrationTarget                      target;
    std::shared_ptr<CalibrationPluginCapability> capability;
    // The formal unload lease: the admission prevents ordinary unload/disable, and this counter
    // makes the bounded shutdown path wait for this run before tearing the Python module down.
    std::optional<PluginCapabilityInterface::RefCounter> lease;
    // Keeps interpreter shutdown from finalizing Python underneath a live calibration, even in the
    // gap between the worker's GIL guards. Created and released on the preparation thread.
    std::optional<PythonRuntimeLease>            runtime_lease;
    PluginManager::CalibrationAdmission          admission;
    std::shared_ptr<std::atomic<bool>>           cancelled;
    // The window this run was admitted for, as an opaque identity: every mutation compares it with
    // the current Plater on the UI thread and the value is never dereferenced.
    std::uintptr_t                               plater_identity{0};
    uint64_t                                     revision{0};
    bool                                         presets_dirty{false};
    std::string                                  printer_preset;
    std::string                                  print_preset;
    std::vector<std::string>                     filament_presets;
    Ops::Prompts                                 prompts{Ops::Prompts::Ask};
    nlohmann::json                               parameters;
    GUI::CalibrationPrepareOutcome               outcome{GUI::CalibrationPrepareOutcome::Failed};
    std::string                                  error;
};

std::mutex                          g_run_mutex;
std::shared_ptr<CalibrationRun>     g_active_run;

std::shared_ptr<CalibrationRun> begin_run(const PluginCalibrationTarget& target,
                                          std::uintptr_t expected_plater_identity, const nlohmann::json& parameters,
                                          Ops::Prompts prompts, bool allow_project_discard,
                                          std::shared_ptr<std::atomic<bool>> cancel_token, std::string& error)
{
    error.clear();
    if (wxTheApp == nullptr) {
        error = _u8L("The application is not ready to prepare a calibration.");
        return {};
    }
    GUI::Plater* plater = wxGetApp().plater();
    if (plater == nullptr ||
        (expected_plater_identity != 0 && reinterpret_cast<std::uintptr_t>(plater) != expected_plater_identity)) {
        error = _u8L("The project window changed. Open the calibration again.");
        return {};
    }
    if (target.instance_id == 0 || target.plugin_key.empty() || target.capability_name.empty()) {
        error = plugin_calibration_unavailable_error();
        return {};
    }
    if (!cancel_token)
        cancel_token = std::make_shared<std::atomic<bool>>(false);

    auto admission = PluginManager::instance().begin_calibration_admission(
        target.plugin_key, target.capability_name, cancel_token, target.instance_id);
    if (!admission) {
        // If the exact instance is still present and enabled, the single admission slot is what
        // refused this run; otherwise the retained capability is gone, disabled or replaced.
        const bool still_present = PluginManager::instance().get_plugin_capability_instance(
            PluginCapabilityId{PluginCapabilityType::Calibration, target.capability_name, target.plugin_key},
            target.instance_id, /*only_enabled=*/true) != nullptr;
        error = still_present ? _u8L("Another plugin calibration is already preparing the project.") : plugin_calibration_unavailable_error();
        return {};
    }
    auto capability = std::dynamic_pointer_cast<CalibrationPluginCapability>(admission->capability);
    if (!capability || capability->instance_id() != target.instance_id) {
        PluginManager::instance().end_calibration_admission(*admission);
        error = plugin_calibration_unavailable_error();
        return {};
    }
    if (plater->printer_technology() != ptFFF) {
        PluginManager::instance().end_calibration_admission(*admission);
        error = _u8L("Plugin calibrations require a filament printer.");
        return {};
    }
    if (prompts == Ops::Prompts::Skip && plater->is_project_dirty() && !allow_project_discard) {
        PluginManager::instance().end_calibration_admission(*admission);
        error = _u8L("The project has unsaved changes.");
        return {};
    }
    CalibrationRunContext preset_state;
    capture_calibration_preset_state(preset_state);
    if (prompts == Ops::Prompts::Skip && preset_state.presets_dirty) {
        PluginManager::instance().end_calibration_admission(*admission);
        error = _u8L("Save or discard modified presets before preparing a plugin calibration.");
        return {};
    }
    if (PresetBundle* bundle = wxGetApp().preset_bundle; bundle != nullptr) {
        const Preset* slot = bundle->filament_presets.empty() ? nullptr :
                             bundle->filaments.find_preset(bundle->filament_presets.front());
        if (bundle->printers.get_selected_preset().is_project_embedded ||
            bundle->prints.get_selected_preset().is_project_embedded || (slot != nullptr && slot->is_project_embedded)) {
            PluginManager::instance().end_calibration_admission(*admission);
            error = _u8L("Select saved presets before preparing a plugin calibration.");
            return {};
        }
    }

    auto run             = std::make_shared<CalibrationRun>();
    run->target          = target;
    run->capability      = std::move(capability);
    run->admission       = std::move(*admission);
    run->cancelled       = std::move(cancel_token);
    run->plater_identity = reinterpret_cast<std::uintptr_t>(plater);
    run->revision         = plater->project_revision();
    run->presets_dirty    = preset_state.presets_dirty;
    run->printer_preset   = std::move(preset_state.printer_preset);
    run->print_preset     = std::move(preset_state.print_preset);
    run->filament_presets = std::move(preset_state.filament_presets);
    run->prompts          = prompts;
    run->parameters       = parameters;

    bool already_running = false;
    {
        std::lock_guard<std::mutex> lock(g_run_mutex);
        already_running = static_cast<bool>(g_active_run);
        if (!already_running)
            g_active_run = run;
    }
    if (already_running) {
        PluginManager::instance().end_calibration_admission(run->admission);
        error = _u8L("Another plugin calibration is preparing the project.");
        return {};
    }
    run->lease.emplace(*run->capability);
    return run;
}

void end_run(const std::shared_ptr<CalibrationRun>& run)
{
    {
        std::lock_guard<std::mutex> lock(g_run_mutex);
        if (g_active_run == run)
            g_active_run.reset();
    }
    run->lease.reset();
    run->runtime_lease.reset();
    PluginManager::instance().end_calibration_admission(run->admission);
}

constexpr std::size_t max_calibration_parameters_bytes = 1024 * 1024;

bool prepare_calibration_parameters(const std::shared_ptr<CalibrationRun>& run,
                                    const std::function<bool()>& cancelled, Calib_Params& params, std::string& error)
{
    if (cancelled && cancelled()) {
        error = _u8L("Calibration cancelled.");
        return false;
    }
    if (!run->parameters.is_object() || run->parameters.dump().size() > max_calibration_parameters_bytes) {
        error = _u8L("Calibration parameters must be a JSON object no larger than 1 MiB.");
        return false;
    }
    if (const auto hook = begin_target_hook(run->target, error)) {
        const auto capability = hook->as<CalibrationPluginCapability>();
        if (!capability)
            return false;
        params = capability->default_params(CalibMode::Calib_None, DynamicPrintConfig{}, false);
    } else {
        return false;
    }
    if (cancelled && cancelled()) {
        error = _u8L("Calibration cancelled.");
        return false;
    }
    if (!calibration_params_from_json(run->parameters, params, error))
        return false;
    if (cancelled && cancelled()) {
        error = _u8L("Calibration cancelled.");
        return false;
    }
    std::string plugin_error;
    if (const auto hook = begin_target_hook(run->target, error)) {
        const auto capability = hook->as<CalibrationPluginCapability>();
        if (!capability)
            return false;
        plugin_error = capability->check_message(params);
    } else {
        return false;
    }
    if (cancelled && cancelled()) {
        error = _u8L("Calibration cancelled.");
        return false;
    }
    if (!plugin_error.empty()) {
        error = plugin_error;
        return false;
    }
    return true;
}

void execute_run(const std::shared_ptr<CalibrationRun>& run, const CalibrationRunUi& run_ui,
                 const std::function<bool()>& externally_cancelled)
{
    if (PythonInterpreter::instance().is_initialized())
        run->runtime_lease.emplace(PythonInterpreter::instance().acquire_runtime_lease());
    const auto cancelled = [run, externally_cancelled]() {
        return run->cancelled->load(std::memory_order_acquire) || (externally_cancelled && externally_cancelled());
    };

    CalibrationRunContext context;
    context.run_ui        = run_ui;
    context.cancelled     = cancelled;
    context.revision        = run->revision;
    context.presets_dirty   = run->presets_dirty;
    context.printer_preset   = run->printer_preset;
    context.print_preset     = run->print_preset;
    context.filament_presets = run->filament_presets;

    try {
        PythonGILState gil;
        if (!gil) {
            run->outcome = CalibrationPrepareOutcome::Failed;
            run->error = _u8L("Python interpreter is shutting down.");
        } else {
            PluginCapabilityInterface::RefCounter ref_counter(*run->capability);
            std::optional<ScopedPluginAuditContext> audit;
            if (!run->capability->audit_plugin_key().empty())
                audit.emplace(run->capability->audit_plugin_key(), run->capability->name());

            Calib_Params params;
            std::string  error;
            if (!prepare_calibration_parameters(run, cancelled, params, error)) {
                run->outcome = cancelled() ? CalibrationPrepareOutcome::Cancelled : CalibrationPrepareOutcome::Failed;
                run->error   = error;
            } else if (cancelled()) {
                run->outcome = CalibrationPrepareOutcome::Cancelled;
                run->error   = _u8L("Calibration cancelled.");
            } else {
                run->outcome = run->capability->prepare_with_context(run->plater_identity, params, run->prompts, context);
                run->error   = run->capability->last_error();
            }
        }
    } catch (const std::exception& exception) {
        run->outcome = CalibrationPrepareOutcome::Failed;
        run->error   = exception.what();
        BOOST_LOG_TRIVIAL(error) << "Calibration plugin '" << run->target.id << "' failed: " << exception.what();
    } catch (...) {
        run->outcome = CalibrationPrepareOutcome::Failed;
        run->error   = _u8L("The calibration plugin failed.");
        BOOST_LOG_TRIVIAL(error) << "Calibration plugin '" << run->target.id << "' failed";
    }

    // A cancellation observed at the last boundary is the outcome, whether it came from the dialog
    // or from the automation job's ctx.cancelled(). Otherwise keep the capability's own outcome:
    // declining a project prompt is Cancelled even when the cancellation token was never set.
    if (run->outcome != CalibrationPrepareOutcome::Prepared && cancelled()) {
        run->cancelled->store(true, std::memory_order_release);
        run->outcome = CalibrationPrepareOutcome::Cancelled;
    }
    if (run->outcome == CalibrationPrepareOutcome::Cancelled && run->error.empty())
        run->error = _u8L("Calibration cancelled.");
    else if (run->outcome == CalibrationPrepareOutcome::Failed && run->error.empty())
        run->error = _u8L("The calibration plugin failed.");

    // The admission is released only after Python and every claimed UI call have returned.
    end_run(run);
}

void post_completion(PluginCalibrationCompletion completion, bool prepared, bool cancelled, std::string error)
{
    if (!completion)
        return;
    // Without an application there is no window left to notify; never touch a dialog from the worker.
    if (wxTheApp == nullptr)
        return;
    auto deliver = [completion = std::move(completion), prepared, cancelled, error = std::move(error)]() mutable {
        completion(prepared, cancelled, std::move(error));
    };
    if (wxIsMainThread())
        deliver();
    else
        wxGetApp().CallAfter(deliver);
}

bool start_plugin_calibration_target(std::uintptr_t plater_identity, const PluginCalibrationTarget& target,
                                     const nlohmann::json& parameters, Ops::Prompts prompts,
                                     PluginCalibrationCompletion completion, bool allow_project_discard,
                                     std::shared_ptr<std::atomic<bool>> cancel_token)
{
    if (!wxIsMainThread()) {
        post_completion(std::move(completion), false, false, _u8L("Plugin calibrations must be started on the UI thread."));
        return false;
    }

    std::string error;
    auto run = begin_run(target, plater_identity, parameters, prompts, allow_project_discard, std::move(cancel_token), error);
    if (!run) {
        post_completion(std::move(completion), false, false, error);
        return false;
    }

    const CalibrationRunUi run_ui = [](const std::function<void()>& fn) { PluginHostUi::run_on_ui_thread(fn); };
    auto completion_ptr = std::make_shared<PluginCalibrationCompletion>(std::move(completion));
    try {
        std::thread([run, run_ui, completion_ptr] {
            execute_run(run, run_ui, {});
            const bool prepared  = run->outcome == CalibrationPrepareOutcome::Prepared;
            const bool cancelled = run->outcome == CalibrationPrepareOutcome::Cancelled;
            post_completion(*completion_ptr, prepared, cancelled, run->error);
        }).detach();
    } catch (const std::exception& exception) {
        end_run(run);
        post_completion(*completion_ptr, false, false, exception.what());
        return false;
    }
    return true;
}

} // namespace

bool validate_printer_calibration_message(const nlohmann::json& message, std::string& error)
{
    error.clear();
    if (!json_depth_within(message, kMaxJsonConversionDepth)) {
        error = _u8L("The printer calibration message is nested too deeply.");
        return false;
    }
    if (!json_numbers_finite(message)) {
        error = _u8L("Printer calibration messages must contain finite numbers.");
        return false;
    }
    std::size_t min_encoded = 0;
    if (!json_min_encoded_size_within(message, kPrinterCalibrationMaxMessageBytes, min_encoded)) {
        error = _u8L("Printer calibration messages must be no larger than 1 MiB.");
        return false;
    }
    const std::string encoded = message.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    if (encoded.size() > kPrinterCalibrationMaxMessageBytes) {
        error = _u8L("Printer calibration messages must be no larger than 1 MiB.");
        return false;
    }
    return true;
}

bool load_printer_calibration_ui(const PrinterCalibrationPluginTarget& target, std::string& html, std::string& error)
{
    html.clear();
    error.clear();
    if (!wxIsMainThread()) {
        error = _u8L("Printer calibration pages can only be loaded on the UI thread.");
        return false;
    }
    if (PluginManager::instance().is_shutting_down()) {
        error = printer_calibration_unavailable_error();
        return false;
    }
    if (!resolve_registered_printer_target(target, error))
        return false;
    auto hook = begin_printer_capability_hook(target, error);
    if (!hook)
        return false;
    const auto capability = hook->as<PrinterCalibrationPluginCapability>();
    if (!capability) {
        error = printer_calibration_unavailable_error();
        return false;
    }
    if (PluginManager::instance().is_shutting_down()) {
        error = printer_calibration_unavailable_error();
        return false;
    }
    html = capability->ui_html();
    if (html.empty()) {
        error = _u8L("The printer calibration plugin supplies no usable UI.");
        return false;
    }
    return true;
}

bool dispatch_printer_calibration_message(const PrinterCalibrationPluginTarget& target,
                                          const nlohmann::json& message,
                                          const nlohmann::json& printer,
                                          nlohmann::json& response,
                                          std::string& error)
{
    response = nullptr;
    error.clear();
    if (!wxIsMainThread()) {
        error = _u8L("Printer calibration messages can only be dispatched on the UI thread.");
        return false;
    }
    if (PluginManager::instance().is_shutting_down()) {
        error = printer_calibration_unavailable_error();
        return false;
    }
    if (!resolve_registered_printer_target(target, error))
        return false;
    auto hook = begin_printer_capability_hook(target, error);
    if (!hook)
        return false;
    const auto capability = hook->as<PrinterCalibrationPluginCapability>();
    if (!capability) {
        error = printer_calibration_unavailable_error();
        return false;
    }
    if (PluginManager::instance().is_shutting_down()) {
        error = printer_calibration_unavailable_error();
        return false;
    }
    return capability->handle_message(message, printer, response, error);
}

std::vector<PluginCalibrationEntry> list_plugin_calibrations()
{
    // The registry is the single source for both the menu and automation. Asking each entry's adapter
    // for defaults resolves the live capability, so a plugin that has just gone away yields empty
    // defaults instead of a dangling Python object. Only desktop project entries are listed; hosted
    // printer calibration entries have no project defaults and must not be dereferenced here.
    std::vector<PluginCalibrationEntry> entries;
    const DynamicPrintConfig&           printer = edited_printer_config();
    for (const CalibrationEntryHandle& stored : calibration_registry().entries()) {
        if (!is_plugin_project_calibration_entry(stored) || stored->calibration == nullptr)
            continue;
        try {
            PluginCalibrationEntry entry;
            entry.provider = stored->provider;
            entry.id       = stored->id;
            entry.label    = stored->menu_label;
            entry.defaults = calibration_params_to_json(stored->calibration->default_params(CalibMode::Calib_None, printer, false));
            entries.push_back(std::move(entry));
        } catch (const std::exception& error) {
            BOOST_LOG_TRIVIAL(error) << "Could not list calibration plugin '" << stored->id << "': " << error.what();
        } catch (...) {
            BOOST_LOG_TRIVIAL(error) << "Could not list calibration plugin '" << stored->id << "'";
        }
    }
    return entries;
}

void reconcile_plugin_calibrations(const std::string& plugin_key)
{
    if (plugin_key.empty())
        return;
    if (!wxIsMainThread()) {
        // The registry belongs to the UI thread. Without an application there is no UI thread to
        // own the mutation, so skip rather than mutate from a plugin-load worker.
        GUI_App* app = dynamic_cast<GUI_App*>(wxTheApp);
        if (app == nullptr || app->is_closing()) {
            BOOST_LOG_TRIVIAL(warning) << "Skipping calibration reconciliation off the UI thread for plugin '" << plugin_key << "'";
            return;
        }
        app->CallAfter([plugin_key, app] {
            if (!app->is_closing())
                reconcile_plugin_calibrations(plugin_key);
        });
        return;
    }

    enum class DesiredKind { Desktop, Printer };
    struct DesiredEntry
    {
        std::string   id;
        std::string   name;
        std::string   label;
        std::uint64_t instance_id{0};
        DesiredKind   kind{DesiredKind::Desktop};
    };

    std::vector<DesiredEntry> desired;
    for (const auto& base :
         PluginManager::instance().get_plugin_capabilities(plugin_key, PluginCapabilityType::Calibration, /*only_enabled=*/true)) {
        if (!base || (base->type() != PluginCapabilityType::Calibration))
            continue;
        try {
            const auto lease = PluginManager::instance().begin_capability_hook(
                PluginCapabilityId{PluginCapabilityType::Calibration, base->name(), base->audit_plugin_key()},
                base->instance_id());
            if (!lease)
                continue;
            ScopedCapabilityHook hook(std::move(*lease));
            if (!hook)
                continue;

            DesiredEntry entry;
            entry.name        = base->name();
            entry.instance_id = base->instance_id();
            if (const auto desktop = hook.as<CalibrationPluginCapability>()) {
                // The label is Python text. Copy it once here; the registry owns the string and the menu
                // shows it verbatim. The hook lease keeps an unload from tearing the call down underneath it.
                entry.kind  = DesiredKind::Desktop;
                entry.id    = std::string(desktop->id());
                entry.label = desktop->label();
            } else if (const auto printer = hook.as<PrinterCalibrationPluginCapability>()) {
                entry.kind  = DesiredKind::Printer;
                entry.id    = std::string(printer->id());
                entry.label = printer->label();
            } else {
                continue;
            }
            if (!entry.id.empty())
                desired.push_back(std::move(entry));
        } catch (const std::exception& error) {
            BOOST_LOG_TRIVIAL(error) << "Could not register calibration plugin '" << plugin_key << "/" << base->name()
                                     << "': " << error.what();
        } catch (...) {
            BOOST_LOG_TRIVIAL(error) << "Could not register calibration plugin '" << plugin_key << "/" << base->name() << "'";
        }
    }

    CalibrationRegistry& registry = calibration_registry();

    // Remove entries this plugin no longer offers, including all of them after an unload or disable,
    // or an entry whose capability instance or facet was replaced. A still-current entry is left
    // untouched so reconciliation does not churn the registry.
    for (const CalibrationEntryHandle& entry : registry.entries()) {
        if (!is_plugin_calibration_entry(entry) || entry->provider != plugin_key)
            continue;
        const auto desired_it = std::find_if(desired.begin(), desired.end(),
                                             [&entry](const DesiredEntry& item) { return item.id == entry->id; });
        bool still_offered = false;
        if (desired_it != desired.end()) {
            if (desired_it->kind == DesiredKind::Desktop) {
                const auto* adapter = dynamic_cast<const PluginCalibrationAdapter*>(entry->calibration.get());
                still_offered = adapter != nullptr && adapter->instance_id() == desired_it->instance_id;
            } else {
                const auto* adapter = dynamic_cast<const PluginPrinterCalibrationAdapter*>(entry->printer_calibration.get());
                still_offered = adapter != nullptr && adapter->instance_id() == desired_it->instance_id;
            }
        }
        if (!still_offered)
            registry.remove(entry->id);
    }

    for (const DesiredEntry& item : desired) {
        if (const CalibrationEntryHandle existing = registry.find(item.id); existing != nullptr) {
            bool matches = false;
            if (existing->provider == plugin_key) {
                if (item.kind == DesiredKind::Desktop) {
                    const auto* existing_adapter = dynamic_cast<const PluginCalibrationAdapter*>(existing->calibration.get());
                    matches = existing_adapter != nullptr && existing_adapter->instance_id() == item.instance_id;
                } else {
                    const auto* existing_adapter =
                        dynamic_cast<const PluginPrinterCalibrationAdapter*>(existing->printer_calibration.get());
                    matches = existing_adapter != nullptr && existing_adapter->instance_id() == item.instance_id;
                }
            }
            if (!matches)
                BOOST_LOG_TRIVIAL(error) << "Calibration plugin entry '" << item.id << "' is already registered by provider '"
                                         << existing->provider << "'";
            continue;
        }

        CalibrationEntry entry;
        entry.id                 = item.id;
        entry.provider           = plugin_key;
        entry.translate_metadata = false;
        entry.lifetime           = CalibrationSessionLifetime::Fresh;
        if (item.kind == DesiredKind::Printer) {
            entry.panel_label         = item.label.empty() ? item.name : item.label;
            // Printer calibration plugin entries are hosted panel pages only: no menu metadata and no
            // ProjectCalibration facet. The literal label is shown verbatim by the panel.
            entry.printer_calibration = std::make_shared<PluginPrinterCalibrationAdapter>(plugin_key, item.name, item.instance_id);
        } else {
            entry.menu_label = item.label;
            // The provider supplies both strings already localized: the plugin's own label and the
            // host's generic tooltip. `translate_metadata` keeps the menu from translating either again.
            entry.tooltip    = _u8L("Plugin calibration");
            entry.menu_group = "plugin";
            entry.calibration = std::make_shared<PluginCalibrationAdapter>(plugin_key, item.name, item.instance_id);
        }
        if (!registry.add(std::move(entry)))
            BOOST_LOG_TRIVIAL(error) << "Could not register calibration plugin entry '" << item.id << "'";
    }
}

void reconcile_all_plugin_calibrations()
{
    if (!wxIsMainThread()) {
        // The registry belongs to the UI thread. Without an application there is no UI thread to
        // own the mutation, so skip rather than mutate from a plugin-load worker.
        GUI_App* app = dynamic_cast<GUI_App*>(wxTheApp);
        if (app == nullptr || app->is_closing()) {
            BOOST_LOG_TRIVIAL(warning) << "Skipping calibration reconciliation off the UI thread";
            return;
        }
        app->CallAfter([app] {
            if (!app->is_closing())
                reconcile_all_plugin_calibrations();
        });
        return;
    }

    std::set<std::string> plugin_keys;
    for (const auto& base :
         PluginManager::instance().get_plugin_capabilities("", PluginCapabilityType::Calibration, /*only_enabled=*/false)) {
        if (base)
            plugin_keys.insert(base->audit_plugin_key());
    }
    // A provider can also be named only by an entry left over from a capability that is gone.
    for (const CalibrationEntryHandle& entry : calibration_registry().entries()) {
        if (is_plugin_calibration_entry(entry))
            plugin_keys.insert(entry->provider);
    }
    for (const std::string& plugin_key : plugin_keys)
        reconcile_plugin_calibrations(plugin_key);
}

bool start_plugin_calibration(std::uintptr_t plater_identity,
                              const std::string& id,
                              const nlohmann::json& parameters,
                              Ops::Prompts prompts,
                              PluginCalibrationCompletion completion,
                              bool allow_project_discard,
                              std::shared_ptr<std::atomic<bool>> cancel_token)
{
    if (!wxIsMainThread()) {
        post_completion(std::move(completion), false, false, _u8L("Plugin calibrations must be started on the UI thread."));
        return false;
    }
    PluginCalibrationTarget target;
    std::string             error;
    if (!resolve_registered_target(id, target, error)) {
        post_completion(std::move(completion), false, false, error);
        return false;
    }
    return start_plugin_calibration_target(plater_identity, target, parameters, prompts, std::move(completion),
                                           allow_project_discard, std::move(cancel_token));
}

bool run_plugin_calibration(const std::string& id,
                            const nlohmann::json& parameters,
                            Ops::Prompts prompts,
                            bool allow_project_discard,
                            const CalibrationRunUi& run_ui,
                            const std::function<bool()>& cancelled,
                            std::string& error,
                            bool* was_cancelled)
{
    error.clear();
    if (was_cancelled != nullptr)
        *was_cancelled = false;
    if (!run_ui) {
        error = _u8L("The calibration has no UI marshaller.");
        return false;
    }

    std::shared_ptr<CalibrationRun> run;
    run_ui([&] {
        PluginCalibrationTarget target;
        if (!resolve_registered_target(id, target, error))
            return;
        run = begin_run(target, 0, parameters, prompts, allow_project_discard, {}, error);
    });
    if (!run)
        return false;

    execute_run(run, run_ui, cancelled);
    error = run->error;
    if (was_cancelled != nullptr)
        *was_cancelled = run->outcome == CalibrationPrepareOutcome::Cancelled;
    return run->outcome == CalibrationPrepareOutcome::Prepared;
}

namespace {

// The registry prepare path may be called on the UI thread or from an ordinary C++ worker.
// Python preparation runs synchronously on the calling thread (which becomes the CalibrationHost
// owner thread); every Plater operation is marshalled to the UI thread through PluginHostUi, whose
// UI marshaller releases the GIL only when the caller already holds it.
CalibrationPrepareOutcome prepare_plugin_calibration_target(const PluginCalibrationTarget& target, Plater& plater,
                                                             const Calib_Params& params, Ops::Prompts prompts)
{
    if (wxTheApp == nullptr) {
        BOOST_LOG_TRIVIAL(error) << "Cannot prepare plugin calibration '" << target.id << "' without an application";
        return CalibrationPrepareOutcome::Failed;
    }

    const nlohmann::json parameters = calibration_params_to_json(params);
    const std::uintptr_t plater_identity = reinterpret_cast<std::uintptr_t>(&plater);
    const CalibrationRunUi run_ui = [](const std::function<void()>& fn) { PluginHostUi::run_on_ui_thread(fn); };

    std::string                     error;
    std::shared_ptr<CalibrationRun> run;
    try {
        if (wxIsMainThread())
            run = begin_run(target, plater_identity, parameters, prompts, /*allow_project_discard=*/false, {}, error);
        else
            run_ui([&] {
                run = begin_run(target, plater_identity, parameters, prompts, /*allow_project_discard=*/false, {}, error);
            });
    } catch (const std::exception& exception) {
        BOOST_LOG_TRIVIAL(error) << "Could not prepare plugin calibration '" << target.id << "': " << exception.what();
        return CalibrationPrepareOutcome::Failed;
    } catch (...) {
        BOOST_LOG_TRIVIAL(error) << "Could not prepare plugin calibration '" << target.id << "': unknown error";
        return CalibrationPrepareOutcome::Failed;
    }
    if (!run) {
        BOOST_LOG_TRIVIAL(error) << "Could not prepare plugin calibration '" << target.id << "': " << error;
        return CalibrationPrepareOutcome::Failed;
    }
    execute_run(run, run_ui, {});
    if (run->outcome != CalibrationPrepareOutcome::Prepared && !run->error.empty())
        BOOST_LOG_TRIVIAL(info) << "Plugin calibration '" << target.id << "' preparation ended: " << run->error;
    return run->outcome;
}

} // namespace

CalibrationPrepareOutcome prepare_plugin_calibration_capability(const std::string& plugin_key,
                                                                const std::string& capability_name,
                                                                std::uint64_t      instance_id,
                                                                Plater&            plater,
                                                                const Calib_Params& params,
                                                                Ops::Prompts        prompts)
{
    PluginCalibrationTarget target;
    target.id              = "plugin:" + plugin_key + "/" + capability_name;
    target.plugin_key      = plugin_key;
    target.capability_name = capability_name;
    target.instance_id     = instance_id;
    return prepare_plugin_calibration_target(target, plater, params, prompts);
}

namespace {

bool show_plugin_calibration_target(wxWindow* parent, Plater& plater, const PluginCalibrationTarget& target)
{
    if (!wxIsMainThread())
        return false;
    std::string error;
    auto hook = begin_target_hook(target, error);
    if (!hook) {
        MessageDialog(parent, wxString::FromUTF8(error.c_str()), _L("Calibration"), wxOK | wxICON_ERROR).ShowModal();
        return false;
    }
    if (wxGetApp().plater() != &plater) {
        MessageDialog(parent, _L("The project window changed. Open the calibration again."), _L("Calibration"), wxOK | wxICON_ERROR)
            .ShowModal();
        return false;
    }
    // Keep only the identity across the modal loop; the reference is not used after this point.
    const std::uintptr_t plater_identity = reinterpret_cast<std::uintptr_t>(&plater);

    try {
        std::string html;
        std::string label;
        nlohmann::json defaults;
        {
            const auto capability = hook->as<CalibrationPluginCapability>();
            if (!capability) {
                hook.reset();
                MessageDialog(parent, _L("The calibration plugin is unavailable, disabled, or was replaced. Open the calibration again."),
                              _L("Calibration"), wxOK | wxICON_ERROR)
                    .ShowModal();
                return false;
            }
            html     = capability->ui_html();
            label    = capability->label();
            defaults = calibration_params_to_json(capability->default_params(CalibMode::Calib_None, edited_printer_config(), false));
        }
        // The dialog owns only copied data; do not retain the Python instance across its modal loop.
        hook.reset();
        if (html.empty()) {
            MessageDialog(parent, _L("The calibration plugin supplies no UI."), _L("Calibration"), wxOK | wxICON_ERROR).ShowModal();
            return false;
        }

        auto started       = std::make_shared<bool>(false);
        auto prepared      = std::make_shared<bool>(false);
        auto startup_error = std::make_shared<std::string>();
        auto dialog_ptr    = std::make_shared<CalibrationPluginDialog*>(nullptr);
        auto lifetime      = std::make_shared<std::weak_ptr<std::atomic<bool>>>();
        auto cancel_token  = std::make_shared<std::atomic<bool>>(false);
        CalibrationPluginDialog dialog(parent, label, html, defaults, [&](const nlohmann::json& parameters, std::string& error) {
            // Reset the per-attempt state so a synchronous refusal after an earlier finished run is
            // reported by this attempt instead of being mistaken for an async completion.
            *started = false;
            *prepared = false;
            startup_error->clear();
            *started = start_plugin_calibration_target(
                plater_identity, target, parameters, Ops::Prompts::Ask,
                [started, prepared, startup_error, dialog_ptr, lifetime](bool run_prepared, bool cancelled, std::string error) {
                    // A synchronous failure before the worker starts runs while `started` is still false;
                    // keep its message for the Prepare callback that is about to return false.
                    if (!*started) {
                        *startup_error = std::move(error);
                        return;
                    }
                    auto alive = lifetime->lock();
                    if (!alive || !alive->load(std::memory_order_acquire) || *dialog_ptr == nullptr)
                        return;
                    *prepared = run_prepared;
                    (*dialog_ptr)->complete(run_prepared, cancelled, std::move(error));
                },
                /*allow_project_discard=*/false, cancel_token);
            if (!*started) {
                error = startup_error->empty() ? _u8L("The calibration worker could not be started.") : *startup_error;
                return false;
            }
            return true;
        });
        *dialog_ptr = &dialog;
        *lifetime   = dialog.lifetime_token();
        dialog.set_cancel_token(cancel_token);
        dialog.ShowModal();
        return *prepared;
    } catch (const std::exception& exception) {
        BOOST_LOG_TRIVIAL(error) << "Calibration plugin '" << target.id << "' UI failed: " << exception.what();
        MessageDialog(parent, _L("The calibration plugin failed. See the log for details."), _L("Calibration"), wxOK | wxICON_ERROR)
            .ShowModal();
    } catch (...) {
        BOOST_LOG_TRIVIAL(error) << "Calibration plugin '" << target.id << "' UI failed";
        MessageDialog(parent, _L("The calibration plugin failed. See the log for details."), _L("Calibration"), wxOK | wxICON_ERROR)
            .ShowModal();
    }
    return false;
}

} // namespace

bool show_plugin_calibration_dialog_host(wxWindow* parent, Plater& plater, const CalibrationEntryHandle& entry)
{
    if (!wxIsMainThread())
        return false;
    PluginCalibrationTarget target;
    std::string             error;
    if (!target_from_entry(entry, target, error)) {
        MessageDialog(parent, wxString::FromUTF8(error.c_str()), _L("Calibration"), wxOK | wxICON_ERROR).ShowModal();
        return false;
    }
    return show_plugin_calibration_target(parent, plater, target);
}

}} // namespace Slic3r::GUI
