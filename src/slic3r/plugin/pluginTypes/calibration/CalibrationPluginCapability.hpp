#pragma once

#include "slic3r/GUI/CalibrationInterface.hpp"
#include "slic3r/plugin/PythonPluginInterface.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <libslic3r/calib.hpp>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <slic3r/GUI/Operations/Outcome.hpp>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace pybind11 { class module_; }

namespace Slic3r {

// One execution of a plugin calibration. The caller supplies the UI marshaller and cancellation
// predicate: a GUI worker uses PluginHostUi, while an MCP job runs on its own thread and uses the
// job's ctx.run_ui/ctx.cancelled. revision and presets_dirty are captured on the UI thread before the
// run starts.
struct CalibrationRunContext
{
    std::function<void(const std::function<void()>&)> run_ui;
    std::function<bool()>                             cancelled;
    uint64_t                                          revision{0};
    bool                                              presets_dirty{false};
    // The edited printer, print and filament presets the run was admitted with. Comparing them
    // before each mutation catches a preset switch, which does not change the project revision.
    std::string              printer_preset;
    std::string              print_preset;
    std::vector<std::string> filament_presets;
};

// Fills the preset fields and presets_dirty from the current GUI state. UI thread only.
void capture_calibration_preset_state(CalibrationRunContext& context);

// The host side of one preparation. It stores only the expected Plater's identity — an opaque value
// that is compared with the current window on the UI thread and never dereferenced. Every operation
// resolves the current Plater on the UI thread and checks identity, revision, preset state,
// cancellation and running work immediately before mutating.
class CalibrationHost
{
public:
    CalibrationHost(std::uintptr_t plater_identity, GUI::Ops::Prompts prompts, CalibrationRunContext context);
    ~CalibrationHost();

    CalibrationHost(const CalibrationHost&)            = delete;
    CalibrationHost& operator=(const CalibrationHost&) = delete;

    bool new_project(const std::string& name);
    bool add_model(const std::string& path);

    bool temperature(const Calib_Params& params);
    bool max_volumetric(const Calib_Params& params);
    bool pressure_advance(const Calib_Params& params);
    bool flow_ratio(const Calib_Params& params);
    bool retraction(const Calib_Params& params);
    bool cornering(const Calib_Params& params);
    bool input_shaping_frequency(const Calib_Params& params);
    bool input_shaping_damping(const Calib_Params& params);
    bool vfa(const Calib_Params& params);

    GUI::CalibrationPrepareOutcome close();
    std::string                    error() const;

    static void RegisterBindings(pybind11::module_& module);

private:
    void         require_owner_thread() const;
    void         require_active() const;
    bool         still_active() const { return m_active.load(std::memory_order_acquire); }
    void         finish_run();
    bool         run_builtin(const Calib_Params& params, CalibMode mode);
    void         refuse(const std::string& error);
    GUI::Plater* current_plater(std::string& error) const;
    bool         preset_state_matches(std::string& error) const;
    bool         ui_state_matches(std::string& error, bool check_running_jobs = true) const;
    void         update_ui_state(GUI::Plater& current);

    std::uintptr_t              m_plater_identity{0}; // compared only, never dereferenced
    GUI::Ops::Prompts           m_prompts;
    CalibrationRunContext       m_context;
    GUI::CalibrationPrepareOutcome m_outcome{GUI::CalibrationPrepareOutcome::Prepared};
    mutable std::mutex          m_error_mutex;
    std::string                 m_error;
    bool                        m_project_started{false};
    bool                        m_builtin_used{false};
    bool                        m_objects_added{false};
    std::atomic<bool>           m_active{true};
    std::thread::id             m_owner_thread;
};

class CalibrationPluginCapability : public PluginCapabilityInterface, public GUI::ProjectCalibration
{
public:
    PluginCapabilityType get_type() const override { return PluginCapabilityType::Calibration; }

    std::string_view id() const override;
    std::string_view provider() const override;
    bool             supports_mode(CalibMode) const override { return false; }

    Calib_Params                   default_params(CalibMode mode, const DynamicPrintConfig& printer, bool bowden) const override;
    CalibParamsError               check(const Calib_Params& params, const DynamicPrintConfig& printer) const override;
    GUI::CalibrationPrepareOutcome prepare(GUI::Plater& plater, const Calib_Params& params, GUI::Ops::Prompts prompts) const override;
    GUI::CalibrationPrepareOutcome prepare_with_context(std::uintptr_t plater_identity, const Calib_Params& params,
                                                        GUI::Ops::Prompts prompts, const CalibrationRunContext& context) const;
    bool open_ui(wxWindow* parent, GUI::Plater* plater, const GUI::CalibrationEntryHandle& entry,
                 wxWeakRef<wxDialog>* cached_dialog) const override;

    std::string label() const;
    std::string ui_html() const;
    std::string check_message(const Calib_Params& params) const;
    std::string last_error() const;

    virtual std::string  get_label() const           = 0;
    virtual Calib_Params get_default_params() const = 0;
    virtual std::string  check_params(const Calib_Params& params) const
    {
        (void) params;
        return {};
    }
    virtual std::string get_ui() const                                                                          = 0;
    virtual void        prepare_plugin(const Calib_Params& params, const std::shared_ptr<CalibrationHost>& host) const = 0;

    static void RegisterBindings(pybind11::module_& module);

private:
    mutable std::mutex  m_id_mutex;
    mutable std::string m_id;
    mutable std::string m_id_plugin_key;
    mutable std::string m_id_capability_name;

    mutable std::mutex  m_last_error_mutex;
    mutable std::string m_last_error;
};

// A printer-hosted calibration capability: one persistent HTML page in the calibration panel. The
// page receives a sanitized snapshot of the selected printer; on_message() is the only plugin call
// the page can make. The class shares PluginCapabilityType::Calibration with the desktop base but
// has no project preparation, parameter or dialog contract.
class PrinterCalibrationPluginCapability : public PluginCapabilityInterface
{
public:
    PluginCapabilityType get_type() const override { return PluginCapabilityType::Calibration; }

    std::string_view id() const;
    std::string_view provider() const;

    std::string label() const;
    std::string ui_html() const;
    // Validates and bounds the message and response, logs Python failures with their traceback and
    // fills error with a user-facing message on refusal. Returns true with response set on success.
    bool handle_message(const nlohmann::json& message, const nlohmann::json& printer, nlohmann::json& response,
                        std::string& error) const;

    virtual std::string  get_label() const = 0;
    virtual std::string  get_ui() const    = 0;
    virtual nlohmann::json on_message(const nlohmann::json& message, const nlohmann::json& printer) const
    {
        (void) message;
        (void) printer;
        return nullptr;
    }

private:
    mutable std::mutex  m_id_mutex;
    mutable std::string m_id;
    mutable std::string m_id_plugin_key;
    mutable std::string m_id_capability_name;
};

} // namespace Slic3r
