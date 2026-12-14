#include "CalibrationPluginCapability.hpp"

#include "CalibrationPluginCapabilityTrampoline.hpp"
#include "CalibrationPluginParameters.hpp"

#include "pybind11/cast.h"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/GUI/PluginCalibrationBridge.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/calib_dlg.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/plugin/PluginJsonPy.hpp"

#include <atomic>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/system/error_code.hpp>
#include <boost/log/trivial.hpp>
#include <cstdint>
#include <mutex>
#include <libslic3r/calib.hpp>
#include <libslic3r/Config.hpp>
#include <functional>
#include <nlohmann/json.hpp>
#include <pybind11/gil.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <slic3r/GUI/Operations/Outcome.hpp>
#include <thread>
#include <slic3r/GUI/CalibrationInterface.hpp>
#include <slic3r/plugin/PythonPluginInterface.hpp>
#include <wx/defs.h>
#include <wx/string.h>
#include <wx/thread.h>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <wx/weakref.h>

namespace py = pybind11;

namespace Slic3r {
namespace {

constexpr std::size_t max_calibration_ui_bytes = 4 * 1024 * 1024;

} // namespace

void capture_calibration_preset_state(CalibrationRunContext& context)
{
    PresetBundle* bundle = GUI::wxGetApp().preset_bundle;
    if (bundle == nullptr) {
        context.printer_preset.clear();
        context.print_preset.clear();
        context.filament_presets.clear();
    } else {
        context.printer_preset   = bundle->printers.get_edited_preset().name;
        context.print_preset     = bundle->prints.get_edited_preset().name;
        context.filament_presets = bundle->filament_presets;
    }
    context.presets_dirty = GUI::wxGetApp().has_current_preset_changes();
}

// ── CalibrationHost ─────────────────────────────────────────────────────────────────────────

CalibrationHost::CalibrationHost(std::uintptr_t plater_identity, GUI::Ops::Prompts prompts, CalibrationRunContext context)
    : m_plater_identity(plater_identity), m_prompts(prompts), m_context(std::move(context)),
      m_owner_thread(std::this_thread::get_id())
{}

CalibrationHost::~CalibrationHost() { m_active.store(false, std::memory_order_release); }

void CalibrationHost::require_owner_thread() const
{
    if (std::this_thread::get_id() != m_owner_thread)
        throw std::runtime_error("This calibration host is run-scoped and may only be used on its preparation thread");
}

void CalibrationHost::require_active() const
{
    require_owner_thread();
    if (!m_active.load(std::memory_order_acquire))
        throw std::runtime_error("This calibration host belongs to a preparation call that has ended");
    if (m_context.cancelled && m_context.cancelled())
        throw std::runtime_error("Calibration cancelled.");
    if (m_plater_identity == 0)
        throw std::runtime_error("The calibration host has no plater");
}

void CalibrationHost::finish_run()
{
    m_context.run_ui = {};
    m_context.cancelled = {};
}

GUI::Plater* CalibrationHost::current_plater(std::string& error) const
{
    GUI::Plater* current = GUI::wxGetApp().plater();
    if (current == nullptr || reinterpret_cast<std::uintptr_t>(current) != m_plater_identity) {
        error = _u8L("The project window changed while the plugin was preparing the test.");
        return nullptr;
    }
    return current;
}

bool CalibrationHost::ui_state_matches(std::string& error, bool check_running_jobs) const
{
    // A callback queued before close() can run after the parent preparation has ended. The owner
    // thread never has one in flight past close(), but check the run token here, inside the UI
    // closure, so a stale callback cannot mutate the project.
    if (!m_active.load(std::memory_order_acquire)) {
        error = "The calibration preparation has ended.";
        return false;
    }
    if (m_context.cancelled && m_context.cancelled()) {
        error = _u8L("Calibration cancelled.");
        return false;
    }
    GUI::Plater* current = current_plater(error);
    if (current == nullptr)
        return false;
    if (check_running_jobs && (current->is_slicing_any() || !current->get_ui_job_worker().is_idle())) {
        error = _u8L("A slicing or UI job is running; wait for it before preparing a plugin calibration.");
        return false;
    }
    if (current->project_revision() != m_context.revision ||
        GUI::wxGetApp().has_current_preset_changes() != m_context.presets_dirty || !preset_state_matches(error)) {
        if (error.empty())
            error = _u8L("The project or its presets changed while the plugin was preparing the test.");
        return false;
    }
    return true;
}

bool CalibrationHost::preset_state_matches(std::string& error) const
{
    PresetBundle* bundle = GUI::wxGetApp().preset_bundle;
    if (bundle == nullptr) {
        error = _u8L("Printer presets are unavailable.");
        return false;
    }
    if (bundle->printers.get_edited_preset().name != m_context.printer_preset ||
        bundle->prints.get_edited_preset().name != m_context.print_preset ||
        bundle->filament_presets != m_context.filament_presets) {
        error = _u8L("The printer or its presets changed while the plugin was preparing the test.");
        return false;
    }
    return true;
}

void CalibrationHost::update_ui_state(GUI::Plater& current)
{
    m_context.revision = current.project_revision();
    capture_calibration_preset_state(m_context);
}

std::string CalibrationHost::error() const
{
    require_owner_thread();
    std::lock_guard<std::mutex> lock(m_error_mutex);
    return m_error;
}

void CalibrationHost::refuse(const std::string& error)
{
    {
        std::lock_guard<std::mutex> lock(m_error_mutex);
        m_error = error;
    }
    m_outcome = GUI::CalibrationPrepareOutcome::Failed;
}

bool CalibrationHost::new_project(const std::string& name)
{
    require_active();
    if (m_project_started || m_builtin_used)
        throw std::runtime_error("A calibration prepares one project; new_project() was already called");

    bool        cancelled = false;
    bool        created   = false;
    std::string error;
    m_context.run_ui([&] {
        if (!ui_state_matches(error))
            return;
        GUI::Plater* current = current_plater(error);
        if (current == nullptr)
            return;
        if (!still_active()) {
            error = "The calibration preparation has ended.";
            return;
        }
        const int result = current->new_project(m_prompts, /*silent=*/false, wxString::FromUTF8(name.c_str()));
        if (result == wxID_CANCEL) {
            cancelled = true;
            return;
        }
        if (m_context.cancelled && m_context.cancelled()) {
            cancelled = true;
            return;
        }
        current->clear_calibration_state();
        update_ui_state(*current);
        created = true;
    });
    if (!created) {
        if (cancelled)
            m_outcome = GUI::CalibrationPrepareOutcome::Cancelled;
        else
            refuse(error.empty() ? _u8L("The project could not be created.") : error);
        return false;
    }
    m_project_started = true;
    return true;
}

bool CalibrationHost::add_model(const std::string& path)
{
    require_active();
    if (!m_project_started || m_builtin_used)
        throw std::runtime_error("add_model() must follow new_project() and cannot follow a built-in calibration operation");

    const boost::filesystem::path model_path(path);
    const std::string            extension = model_path.extension().string();
    if (boost::iequals(extension, ".obj")) {
        // The OBJ reader follows material and texture references to native files outside the audited
        // model path, which this host cannot grant or audit.
        refuse(_u8L("add_model() cannot load an .obj that may reference external material or texture files; use a self-contained format such as .stl or .step"));
        return false;
    }
    if (m_prompts == GUI::Ops::Prompts::Skip && (boost::iequals(extension, ".3mf") || boost::iequals(extension, ".zip"))) {
        refuse(_u8L("add_model() cannot load a .3mf or .zip without prompts; use a built-in calibration operation"));
        return false;
    }
    // Audit the read as the plugin's own operation, before the host touches the path: this is the
    // boundary where its filesystem grants are enforced.
    if (PySys_Audit("open", "ssi", path.c_str(), "r", 0) < 0)
        throw py::error_already_set();
    boost::system::error_code path_error;
    if (!boost::filesystem::is_regular_file(model_path, path_error) || path_error.failed()) {
        refuse(GUI::format(_u8L("The calibration model is not a readable file: %1%"), path));
        return false;
    }

    bool        added     = false;
    bool        cancelled = false;
    std::string error;
    m_context.run_ui([&] {
        if (!ui_state_matches(error, /*check_running_jobs=*/false))
            return;
        GUI::Plater* current = current_plater(error);
        if (current == nullptr)
            return;
        if (!still_active()) {
            error = "The calibration preparation has ended.";
            return;
        }
        added = current->add_model(/*imperial_units=*/false, model_path.string(), m_prompts);
        if (m_context.cancelled && m_context.cancelled()) {
            cancelled = true;
            added     = false;
            return;
        }
        if (added)
            update_ui_state(*current);
    });
    if (cancelled) {
        m_outcome = GUI::CalibrationPrepareOutcome::Cancelled;
        return false;
    }
    if (!added) {
        refuse(error.empty() ? GUI::format(_u8L("The calibration model could not be added: %1%"), path) : error);
        return false;
    }
    m_objects_added = true;
    return true;
}

bool CalibrationHost::run_builtin(const Calib_Params& params, CalibMode mode)
{
    require_active();
    if (m_project_started || m_builtin_used)
        throw std::runtime_error("A calibration prepares one project; a built-in operation was already used");

    Calib_Params prepared = params;
    prepared.mode         = mode;

    GUI::Plater::CalibrationOutcome outcome   = GUI::Plater::CalibrationOutcome::Failed;
    bool                             ran       = false;
    bool                             cancelled = false;
    std::string                      error;
    m_context.run_ui([&] {
        if (!ui_state_matches(error))
            return;
        GUI::Plater* current = current_plater(error);
        if (current == nullptr)
            return;

        PresetBundle* bundle = GUI::wxGetApp().preset_bundle;
        if (bundle == nullptr) {
            error = _u8L("Printer presets are unavailable.");
            return;
        }
        const std::size_t filament_count = std::min(bundle->num_physical_filaments(), bundle->filament_presets.size());
        if (prepared.filament_id < 0 ||
            (filament_count == 0 ? prepared.filament_id != 0 : std::size_t(prepared.filament_id) >= filament_count)) {
            error = filament_count == 0 ? _u8L("No filament slot is available; use slot 0.") :
                                          _u8L("The filament slot is outside the physical filaments this printer offers.");
            return;
        }
        prepared.extruder_id = std::max(GUI::calib_filament_extruder(std::size_t(prepared.filament_id)), 0);
        const auto*       nozzles        = bundle->printers.get_edited_preset().config.option<ConfigOptionFloats>("nozzle_diameter");
        const std::size_t extruder_count = nozzles != nullptr && !nozzles->values.empty() ? nozzles->values.size() : 1;
        if (!validate_builtin_calibration_params(prepared, mode, bundle->printers.get_edited_preset().config, filament_count,
                                                 extruder_count, error))
            return;

        if (!still_active()) {
            error = "The calibration preparation has ended.";
            return;
        }
        m_builtin_used = true;
        switch (mode) {
        case CalibMode::Calib_Temp_Tower: outcome = current->calib_temp(prepared, m_prompts); break;
        case CalibMode::Calib_Vol_speed_Tower: outcome = current->calib_max_vol_speed(prepared, m_prompts); break;
        case CalibMode::Calib_PA_Tower:
        case CalibMode::Calib_PA_Line:
        case CalibMode::Calib_PA_Pattern: outcome = current->calib_pa(prepared, m_prompts); break;
        case CalibMode::Calib_Flow_Rate: outcome = current->calib_flowrate(prepared, m_prompts); break;
        case CalibMode::Calib_Retraction_tower: outcome = current->calib_retraction(prepared, m_prompts); break;
        case CalibMode::Calib_Cornering: outcome = current->Calib_Cornering(prepared, m_prompts); break;
        case CalibMode::Calib_Input_shaping_freq: outcome = current->calib_input_shaping_freq(prepared, m_prompts); break;
        case CalibMode::Calib_Input_shaping_damp: outcome = current->calib_input_shaping_damp(prepared, m_prompts); break;
        case CalibMode::Calib_VFA_Tower: outcome = current->calib_VFA(prepared, m_prompts); break;
        case CalibMode::Calib_None:
        case CalibMode::Calib_Auto_PA_Line:
            error = _u8L("The selected calibration mode has no preparation operation.");
            return;
        }
        if (m_context.cancelled && m_context.cancelled()) {
            cancelled = true;
            return;
        }
        ran = true;
        if (outcome == GUI::Plater::CalibrationOutcome::Prepared)
            update_ui_state(*current);
    });

    if (cancelled) {
        m_outcome = GUI::CalibrationPrepareOutcome::Cancelled;
        return false;
    }
    if (!ran) {
        refuse(error.empty() ? _u8L("The calibration could not be prepared.") : error);
        return false;
    }
    switch (outcome) {
    case GUI::Plater::CalibrationOutcome::Cancelled: m_outcome = GUI::CalibrationPrepareOutcome::Cancelled; return false;
    case GUI::Plater::CalibrationOutcome::Failed: refuse(_u8L("The calibration could not be prepared.")); return false;
    case GUI::Plater::CalibrationOutcome::Prepared: m_objects_added = true; return true;
    }
    refuse(_u8L("The calibration returned an unknown outcome."));
    return false;
}

bool CalibrationHost::temperature(const Calib_Params& params) { return run_builtin(params, CalibMode::Calib_Temp_Tower); }
bool CalibrationHost::max_volumetric(const Calib_Params& params) { return run_builtin(params, CalibMode::Calib_Vol_speed_Tower); }
bool CalibrationHost::pressure_advance(const Calib_Params& params)
{
    return run_builtin(params, params.mode == CalibMode::Calib_PA_Line || params.mode == CalibMode::Calib_PA_Pattern ?
                                   params.mode :
                                   CalibMode::Calib_PA_Tower);
}
bool CalibrationHost::flow_ratio(const Calib_Params& params) { return run_builtin(params, CalibMode::Calib_Flow_Rate); }
bool CalibrationHost::retraction(const Calib_Params& params) { return run_builtin(params, CalibMode::Calib_Retraction_tower); }
bool CalibrationHost::cornering(const Calib_Params& params) { return run_builtin(params, CalibMode::Calib_Cornering); }
bool CalibrationHost::input_shaping_frequency(const Calib_Params& params) { return run_builtin(params, CalibMode::Calib_Input_shaping_freq); }
bool CalibrationHost::input_shaping_damping(const Calib_Params& params) { return run_builtin(params, CalibMode::Calib_Input_shaping_damp); }
bool CalibrationHost::vfa(const Calib_Params& params) { return run_builtin(params, CalibMode::Calib_VFA_Tower); }

GUI::CalibrationPrepareOutcome CalibrationHost::close()
{
    require_owner_thread();
    const bool was_active = m_active.exchange(false, std::memory_order_acq_rel);
    if (!was_active) {
        finish_run();
        return GUI::CalibrationPrepareOutcome::Failed;
    }
    if (m_context.cancelled && m_context.cancelled()) {
        finish_run();
        return GUI::CalibrationPrepareOutcome::Cancelled;
    }
    if (m_outcome != GUI::CalibrationPrepareOutcome::Prepared) {
        const GUI::CalibrationPrepareOutcome outcome = m_outcome;
        finish_run();
        return outcome;
    }
    if (!m_objects_added) {
        refuse(_u8L("The calibration prepared a project but added no objects."));
        finish_run();
        return GUI::CalibrationPrepareOutcome::Failed;
    }

    std::string state_error;
    bool        state_ok    = false;
    bool        has_objects = false;
    m_context.run_ui([&] {
        GUI::Plater* current = current_plater(state_error);
        if (current == nullptr)
            return;
        if (current->project_revision() != m_context.revision ||
            GUI::wxGetApp().has_current_preset_changes() != m_context.presets_dirty || !preset_state_matches(state_error)) {
            if (state_error.empty())
                state_error = _u8L("The project or its presets changed after the calibration prepared the test.");
            return;
        }
        state_ok    = true;
        has_objects = !current->model().objects.empty();
    });
    if (!state_ok || !has_objects) {
        refuse(state_error.empty() ? _u8L("The calibration replaced the project but added no objects.") : state_error);
        finish_run();
        return GUI::CalibrationPrepareOutcome::Failed;
    }
    finish_run();
    return GUI::CalibrationPrepareOutcome::Prepared;
}

std::string_view CalibrationPluginCapability::id() const
{
    const std::string& plugin_key      = audit_plugin_key();
    const std::string& capability_name = name();
    std::lock_guard<std::mutex> lock(m_id_mutex);
    if (m_id_plugin_key != plugin_key || m_id_capability_name != capability_name) {
        m_id_plugin_key      = plugin_key;
        m_id_capability_name = capability_name;
        if (!plugin_key.empty() && !capability_name.empty())
            m_id = "plugin:" + plugin_key + "/" + capability_name;
        else
            m_id.clear();
    }
    return m_id;
}

std::string_view CalibrationPluginCapability::provider() const { return audit_plugin_key(); }

std::string CalibrationPluginCapability::label() const
{
    try {
        std::string text = get_label();
        return text.empty() ? name() : text;
    } catch (const std::exception& error) {
        BOOST_LOG_TRIVIAL(error) << "Calibration plugin '" << id() << "' get_label() failed: " << error.what();
    } catch (...) {
        BOOST_LOG_TRIVIAL(error) << "Calibration plugin '" << id() << "' get_label() failed";
    }
    return name();
}

std::string CalibrationPluginCapability::ui_html() const
{
    try {
        std::string html = get_ui();
        if (html.size() > max_calibration_ui_bytes) {
            BOOST_LOG_TRIVIAL(error) << "Calibration plugin '" << id() << "' UI is larger than 4 MiB; refusing it";
            return {};
        }
        return html;
    } catch (const std::exception& error) {
        BOOST_LOG_TRIVIAL(error) << "Calibration plugin '" << id() << "' get_ui() failed: " << error.what();
    } catch (...) {
        BOOST_LOG_TRIVIAL(error) << "Calibration plugin '" << id() << "' get_ui() failed";
    }
    return {};
}

std::string CalibrationPluginCapability::last_error() const
{
    std::lock_guard<std::mutex> lock(m_last_error_mutex);
    return m_last_error;
}

std::string CalibrationPluginCapability::check_message(const Calib_Params& params) const
{
    try {
        return check_params(params);
    } catch (const std::exception& error) {
        BOOST_LOG_TRIVIAL(error) << "Calibration plugin '" << id() << "' check_params() failed: " << error.what();
    } catch (...) {
        BOOST_LOG_TRIVIAL(error) << "Calibration plugin '" << id() << "' check_params() failed";
    }
    return _u8L("The calibration plugin failed to check its parameters.");
}

Calib_Params CalibrationPluginCapability::default_params(CalibMode mode, const DynamicPrintConfig& printer, bool bowden) const
{
    (void) mode;
    (void) printer;
    (void) bowden;
    try {
        return get_default_params();
    } catch (const std::exception& error) {
        BOOST_LOG_TRIVIAL(error) << "Calibration plugin '" << id() << "' get_default_params() failed: " << error.what();
    } catch (...) {
        BOOST_LOG_TRIVIAL(error) << "Calibration plugin '" << id() << "' get_default_params() failed";
    }
    return Calib_Params{};
}

CalibParamsError CalibrationPluginCapability::check(const Calib_Params& params, const DynamicPrintConfig& printer) const
{
    (void) printer;
    return check_message(params).empty() ? CalibParamsError::None : CalibParamsError::Range;
}

GUI::CalibrationPrepareOutcome CalibrationPluginCapability::prepare(GUI::Plater& plater,
                                                                    const Calib_Params& params,
                                                                    GUI::Ops::Prompts prompts) const
{
    CalibrationRunContext context;
    context.run_ui        = [](const std::function<void()>& fn) { fn(); };
    context.cancelled     = [] { return false; };
    context.revision = plater.project_revision();
    capture_calibration_preset_state(context);
    return prepare_with_context(reinterpret_cast<std::uintptr_t>(&plater), params, prompts, context);
}

GUI::CalibrationPrepareOutcome CalibrationPluginCapability::prepare_with_context(std::uintptr_t plater_identity,
                                                                                  const Calib_Params& params,
                                                                                  GUI::Ops::Prompts prompts,
                                                                                  const CalibrationRunContext& context) const
{
    {
        std::lock_guard<std::mutex> lock(m_last_error_mutex);
        m_last_error.clear();
    }
    if (!is_enabled() || plater_identity == 0)
        return GUI::CalibrationPrepareOutcome::Failed;

    auto host = std::make_shared<CalibrationHost>(plater_identity, prompts, context);
    bool plugin_failed = false;
    try {
        PluginCapabilityInterface::RefCounter guard(*this);
        prepare_plugin(params, host);
    } catch (const std::exception& error) {
        plugin_failed = true;
        BOOST_LOG_TRIVIAL(error) << "Calibration plugin '" << id() << "' preparation failed: " << error.what();
    } catch (...) {
        plugin_failed = true;
        BOOST_LOG_TRIVIAL(error) << "Calibration plugin '" << id() << "' preparation failed";
    }
    const GUI::CalibrationPrepareOutcome outcome = host->close();
    {
        std::lock_guard<std::mutex> lock(m_last_error_mutex);
        if (plugin_failed) {
            if (outcome == GUI::CalibrationPrepareOutcome::Prepared)
                m_last_error = _u8L("The calibration plugin failed after preparing the test; the project may already have changed.");
            else if (outcome == GUI::CalibrationPrepareOutcome::Cancelled)
                m_last_error = _u8L("Calibration cancelled.");
            else
                m_last_error = _u8L("The calibration plugin failed.");
        } else {
            m_last_error = host->error();
        }
    }
    return plugin_failed && outcome == GUI::CalibrationPrepareOutcome::Prepared ? GUI::CalibrationPrepareOutcome::Failed : outcome;
}

bool CalibrationPluginCapability::open_ui(wxWindow* parent,
                                          GUI::Plater* plater,
                                          GUI::CalibrationSessionLifetime lifetime,
                                          wxWeakRef<wxDialog>* cached_dialog) const
{
    (void) lifetime;
    (void) cached_dialog;
    if (plater == nullptr || !wxIsMainThread())
        return false;
    return GUI::show_plugin_calibration_dialog_host(parent, *plater, std::string(id()));
}

// ── Python bindings ────────────────────────────────────────────────────────────────────────

void CalibrationHost::RegisterBindings(py::module_& module)
{
    py::class_<CalibrationHost, std::shared_ptr<CalibrationHost>>(
        module, "CalibrationHost",
        "The host operations a calibration plugin's prepare() may use. One host exists for one\n"
        "preparation call and is invalid after prepare() returns. Use exactly one project route: call a\n"
        "built-in operation such as temperature(params), or call new_project(name) and then add_model(path)\n"
        "one or more times. Every method returns True when it prepared something; a False return means the\n"
        "preparation failed or was cancelled, and error() says why when it failed.")
        .def("error", &CalibrationHost::error, "The reason the last failed operation gives, or an empty string.")
        .def("new_project", &CalibrationHost::new_project, py::arg("name"),
             "Replace the project with a new empty one named `name`, asking the same unsaved-project and\n"
             "modified-preset questions as a built-in calibration. False when the person cancelled.")
        .def("add_model", &CalibrationHost::add_model, py::arg("path"),
             "Add a model file to the project started by new_project(). The path must be one the plugin's\n"
             "filesystem grants allow, and the file must be a regular file. False when it could not be added.")
        .def("temperature", &CalibrationHost::temperature, py::arg("params"), "Prepare the built-in temperature test.")
        .def("max_volumetric", &CalibrationHost::max_volumetric, py::arg("params"), "Prepare the built-in maximum volumetric speed test.")
        .def("pressure_advance", &CalibrationHost::pressure_advance, py::arg("params"),
             "Prepare the built-in pressure advance test; params.mode picks tower, line or pattern.")
        .def("flow_ratio", &CalibrationHost::flow_ratio, py::arg("params"), "Prepare the built-in flow ratio test.")
        .def("retraction", &CalibrationHost::retraction, py::arg("params"), "Prepare the built-in retraction test.")
        .def("cornering", &CalibrationHost::cornering, py::arg("params"), "Prepare the built-in cornering test.")
        .def("input_shaping_frequency", &CalibrationHost::input_shaping_frequency, py::arg("params"),
             "Prepare the built-in input shaping frequency test.")
        .def("input_shaping_damping", &CalibrationHost::input_shaping_damping, py::arg("params"),
             "Prepare the built-in input shaping damping test.")
        .def("vfa", &CalibrationHost::vfa, py::arg("params"), "Prepare the built-in VFA test.");
}

void CalibrationPluginCapability::RegisterBindings(py::module_& module)
{
    BOOST_LOG_TRIVIAL(debug) << "Registering orca.calibration bindings";

    auto calibration = module.def_submodule("calibration", "Plugin calibration API");

    py::class_<Calib_Params>(calibration, "CalibParams",
                             "The typed parameters a calibration passes to its host operation. Start from\n"
                             "get_default_params(), change the fields the plugin's UI collects, and hand the value\n"
                             "to a CalibrationHost operation. Numeric fields are finite millimetres, temperatures,\n"
                             "speeds or ratios according to the operation; the host parameter checks still apply.")
        .def(py::init<>())
        .def_readwrite("filament_id", &Calib_Params::filament_id,
                       "0-based filament slot the test prints with. The host checks it against the current printer.")
        .def_readwrite("extruder_id", &Calib_Params::extruder_id, "0-based extruder printing the test.")
        .def_readwrite("start", &Calib_Params::start, "Start of the swept value.")
        .def_readwrite("end", &Calib_Params::end, "End of the swept value.")
        .def_readwrite("step", &Calib_Params::step, "Step of the swept value where the operation takes one.")
        .def_readwrite("print_numbers", &Calib_Params::print_numbers, "Pressure advance line: print the values.")
        .def_readwrite("freq_start_x", &Calib_Params::freqStartX, "Input shaping: start of the X frequency range.")
        .def_readwrite("freq_end_x", &Calib_Params::freqEndX, "Input shaping: end of the X frequency range.")
        .def_readwrite("freq_start_y", &Calib_Params::freqStartY, "Input shaping: start of the Y frequency range.")
        .def_readwrite("freq_end_y", &Calib_Params::freqEndY, "Input shaping: end of the Y frequency range.")
        .def_readwrite("test_model", &Calib_Params::test_model, "Index of the model variant the operation offers.")
        .def_readwrite("shaper_type", &Calib_Params::shaper_type, "Input shaping: the shaper token to print with.")
        .def_readwrite("accelerations", &Calib_Params::accelerations, "Pressure advance pattern: one test per acceleration and speed.")
        .def_readwrite("speeds", &Calib_Params::speeds, "Pressure advance pattern: speeds to combine with accelerations.")
        .def_readwrite("vfa_layer_height", &Calib_Params::vfa_layer_height, "VFA: layer height; 0 lets the host choose.")
        .def_readwrite("nozzle_based_resize", &Calib_Params::nozzle_based_resize, "Temperature and VFA: scale the model to the nozzle.")
        .def_readwrite("is_linear", &Calib_Params::is_linear, "Flow ratio: the linear (YOLO) variant.")
        .def_readwrite("pass", &Calib_Params::pass, "Flow ratio: 1 or 2. `pass` is a Python keyword; use flow_pass for attribute access.")
        .def_property(
            "flow_pass", [](const Calib_Params& params) { return params.pass; },
            [](Calib_Params& params, int value) {
                if (value != 1 && value != 2)
                    throw py::value_error("flow_pass must be 1 or 2");
                params.pass = value;
            },
            "Flow ratio: 1 or 2. The usable spelling of the `pass` field.")
        .def_property(
            "pattern", [](const Calib_Params& params) { return std::string(infill_pattern_name(params.pattern)); },
            [](Calib_Params& params, const std::string& value) {
                InfillPattern pattern = ipArchimedeanChords;
                if (!infill_pattern_from_name(value, pattern))
                    throw py::value_error("unknown infill pattern: " + value);
                params.pattern = pattern;
            },
            "Flow ratio: top surface pattern, using the print setting's spelling.")
        .def_property(
            "mode", [](const Calib_Params& params) { return std::string(calib_mode_name(params.mode)); },
            [](Calib_Params& params, const std::string& value) {
                CalibMode mode = CalibMode::Calib_None;
                if (!calib_mode_from_name(value, mode))
                    throw py::value_error("unknown calibration mode: " + value);
                params.mode = mode;
            },
            "The pressure advance variant, or the built-in operation the parameters describe.");

    CalibrationHost::RegisterBindings(calibration);
    py::class_<CalibrationPluginCapability, PluginCapabilityInterface, PyCalibrationPluginCapabilityTrampoline,
               std::shared_ptr<CalibrationPluginCapability>>(
        calibration, "CalibrationCapabilityBase",
        "Base for a calibration capability: one custom calibration in the Calibration menu and in\n"
        "automation. The host owns the menu entry, the dialog shell, project replacement prompts and the\n"
        "preparation pipeline. The plugin supplies the label, typed defaults, checks, HTML content and the\n"
        "host operation to run.\n\n"
        "get_name() is required and must be stable and unique among the plugin's calibrations; the host\n"
        "combines it with the plugin key into the calibration's durable identity. get_label(),\n"
        "get_default_params(), get_ui() and prepare() are required. get_ui() returns an HTML document that\n"
        "receives window.orca; to start the preparation it calls\n"
        "window.orca.postMessage({\"type\": \"calibration.prepare\", \"params\": {...}}) with a\n"
        "JSON-compatible CalibParams shape. The host validates the parameters, runs prepare() and closes\n"
        "the dialog on success or reports the failure inside it.")
        .def(py::init<>())
        .def("get_type", &CalibrationPluginCapability::get_type, "Return PluginType.Calibration.")
        .def("get_label", &CalibrationPluginCapability::get_label,
             "Required. Return the calibration's display label for the Calibration menu and dialog title.\n"
             "Presentation only; the identity is get_name() plus the plugin key.")
        .def("get_default_params", &CalibrationPluginCapability::get_default_params,
             "Required. Return the CalibParams the calibration opens with and automation starts from.")
        .def("check_params", &CalibrationPluginCapability::check_params, py::arg("params"),
             "Optional. Return an empty string when params are valid for this calibration, otherwise a\n"
             "message saying what to change. The default accepts every value.")
        .def("get_ui", &CalibrationPluginCapability::get_ui,
             "Required. Return the calibration's HTML UI. The page can read window.orcaCalibration.defaults,\n"
             "a JSON object with the default CalibParams fields. Use window.orca.postMessage() to send\n"
             "{\"type\": \"calibration.prepare\", \"params\": {...}}; the host owns the dialog, the Cancel\n"
             "action and the error display, and pushes {\"type\": \"calibration.error\", \"message\": ...}\n"
             "back to window.orca.onMessage() after a refused preparation. At most 4 MiB.")
        .def("prepare", &CalibrationPluginCapability::prepare_plugin, py::arg("params"), py::arg("host"),
             "Required. Prepare the calibration using params and host. Call one built-in operation such as\n"
             "host.temperature(params), or host.new_project(name) followed by host.add_model(path). Raise to\n"
             "report an error; return normally after a successful operation. The host reports the outcome of\n"
             "the operation it ran.");
}

} // namespace Slic3r
