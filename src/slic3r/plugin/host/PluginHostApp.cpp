#include "PluginHostBindings.hpp"
#include <pybind11/cast.h>
#include <pybind11/gil.h>
#include <pybind11/pybind11.h>
#include <pybind11/pytypes.h>

#include <libslic3r/Model.hpp>
#include <libslic3r/PresetBundle.hpp>
#include <libslic3r/AppConfig.hpp>
#include <libslic3r/Semver.hpp>
#include <libslic3r_version.h>
#include <slic3r/GUI/BuildCommit.hpp>
#include <slic3r/GUI/DeviceCore/DevManager.h>
#include <slic3r/GUI/DeviceManager.hpp>
#include <slic3r/GUI/GUI.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/OpenGLManager.hpp>
#include <slic3r/GUI/Plater.hpp>
#include <slic3r/Utils/CloudProvider.hpp>
#include <slic3r/Utils/NetworkAgent.hpp>
#include <slic3r/Utils/NetworkAgentFactory.hpp>
#include <slic3r/Utils/bambu_networking.hpp>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/optional/optional.hpp>

#include <memory>
#include <stdexcept>
#include <wx/app.h>
#include <wx/string.h>
#include <wx/thread.h>
#include <string>
#include <utility>

namespace py = pybind11;

namespace Slic3r {
namespace {

GUI::Plater* current_plater()
{
    if (wxTheApp == nullptr)
        throw std::runtime_error("OrcaSlicer application is not initialized");

    GUI::Plater* plater = GUI::wxGetApp().plater();
    if (plater == nullptr)
        throw std::runtime_error("Plater is not available");

    return plater;
}

PresetBundle* current_preset_bundle()
{
    if (wxTheApp == nullptr)
        throw std::runtime_error("OrcaSlicer application is not initialized");

    PresetBundle* preset_bundle = GUI::wxGetApp().preset_bundle;
    if (preset_bundle == nullptr)
        throw std::runtime_error("Preset bundle is not available");

    return preset_bundle;
}

GUI::GUI_App& current_app()
{
    if (wxTheApp == nullptr)
        throw std::runtime_error("OrcaSlicer application is not initialized");
    return GUI::wxGetApp();
}

// The plater and the device list are only safe to touch from the UI thread, and the 3MF export
// renders thumbnails, which needs the UI thread's GL context.
void require_main_thread(const char* function_name)
{
    if (!wxIsMainThread())
        throw std::runtime_error(std::string(function_name) + "() must be called from the UI thread");
}

void export_3mf_copy(GUI::Plater& plater, const std::string& path)
{
    require_main_thread("export_3mf_copy");
    if (!boost::iends_with(path, ".3mf"))
        throw py::value_error("export_3mf_copy() needs a path ending in .3mf");
    // The thumbnails are rendered by the 3D view, which may not exist yet while plugins load.
    if (!GUI::OpenGLManager::get_gl_info().is_detected())
        throw std::runtime_error("export_3mf_copy() needs the 3D view, which is not ready yet");
    // The file is written from C++, so raise the audit event Python's open(path, "w") raises: the
    // plugin gets the same deny list, permissions and prompt as for writing the file itself.
    if (PySys_Audit("open", "ssi", path.c_str(), "w", 0) < 0)
        throw py::error_already_set();
    if (!plater.export_3mf_copy(GUI::into_path(GUI::from_u8(path))))
        throw std::runtime_error("Failed to write " + path);
}

bool open_project(GUI::Plater& plater, const std::string& path, bool ask_to_save)
{
    require_main_thread("open_project");
    if (!boost::iends_with(path, ".3mf"))
        throw py::value_error("open_project() needs a path ending in .3mf");
    // The file is read from C++, so raise the audit event Python's open(path) raises: the plugin gets the same deny
    // list, permissions and prompt as for reading the file itself.
    if (PySys_Audit("open", "ssi", path.c_str(), "r", 0) < 0)
        throw py::error_already_set();
    const boost::filesystem::path file = GUI::into_path(GUI::from_u8(path));
    if (!boost::filesystem::is_regular_file(file)) {
        PyErr_SetString(PyExc_FileNotFoundError, ("No such project file: " + path).c_str());
        throw py::error_already_set();
    }
    // Without the question, unsaved changes are never dropped: the project stays as it is. Preset changes count too:
    // saving the project clears its dirty flag, but an edited process preset still makes Plater::load_project()
    // ask about it.
    if (!ask_to_save && (plater.is_project_dirty() || GUI::wxGetApp().has_current_preset_changes()))
        return false;
    // Opened as a project with its settings, as File > Open Project does with Load behavior set to load all: the
    // preference that can load the geometry alone is the person's choice for the files they open themselves.
    bool loaded   = false;
    bool replaced = false;
    {
        // The GIL is released while the prompts are up, so other plugin threads keep running.
        py::gil_scoped_release nogil;
        loaded = plater.load_project(GUI::from_path(file), "<loadall>", &replaced);
    }
    // False means the current project is still open. A load that fails after it was closed leaves an empty project,
    // so it raises instead.
    if (!loaded && replaced)
        throw std::runtime_error("Failed to open " + path + "; the current project was closed");
    return loaded;
}

py::object gl_info()
{
    const GUI::OpenGLManager::GLInfo& info = GUI::OpenGLManager::get_gl_info();
    if (!info.is_detected())
        return py::none();
    py::dict out;
    out["vendor"]       = info.get_vendor();
    out["renderer"]     = info.get_renderer();
    out["version"]      = info.get_version();
    out["glsl_version"] = info.get_glsl_version();
    out["core_profile"] = info.is_core_profile();
    return std::move(out);
}

py::dict app_info()
{
    GUI::GUI_App& app = current_app();
    // The app config has no lock of its own; the UI thread is where it is written.
    require_main_thread("app_info");
    py::dict out;
    out["version"]  = SoftFever_VERSION;
    out["build"]    = GUI::build_commit_label;
    out["mode"]     = app.is_editor() ? "editor" : "gcode viewer";
    out["language"] = GUI::into_u8(app.current_language_code_safe());
    // The app config file is deny-listed for plugins; these are the parts a bug report needs.
    const boost::optional<Semver>& config_version = app.last_config_version();
    out["app_config_version"] = config_version && config_version->valid() ? config_version->to_string_sf() : std::string();
    out["stealth_mode"]       = app.app_config != nullptr && app.app_config->get_stealth_mode();
    out["is_signed_in"]       = app.is_user_login(ORCA_CLOUD_PROVIDER);
    out["is_bambu_signed_in"] = app.is_user_login(BBL_CLOUD_PROVIDER);
    out["network_plugin_version"] = NetworkAgent::is_network_module_loaded() ? NetworkAgent::get_version() : std::string();
    const NetworkLibraryLoadError load_error = NetworkAgent::get_load_error();
    out["network_plugin_error"] = load_error.has_error ? load_error.message : std::string();
    return out;
}

py::object selected_printer()
{
    GUI::GUI_App& app = current_app();
    require_main_thread("selected_printer");
    DeviceManager* devices = app.getDeviceManager();
    MachineObject* machine = devices != nullptr ? devices->get_selected_machine() : nullptr;
    if (machine == nullptr)
        return py::none();
    // Agent, model, link and firmware only: no name, serial, address or access code. Other agents
    // fill the model and firmware with placeholders, so those come from Bambu printers only.
    const bool bambu = machine->printer_agent_id == BBL_PRINTER_AGENT_ID;
    py::dict   out;
    out["agent"]      = machine->printer_agent_id;
    out["model_id"]   = bambu ? machine->printer_type : std::string();
    out["connection"] = machine->connection_type();
    out["online"]     = machine->is_online();
    out["connected"]  = machine->is_connected();
    out["firmware"]   = bambu ? machine->get_ota_version() : std::string();
    return std::move(out);
}

} // namespace

// Access to the live GUI application: the Plater and the module-level
// plater()/model()/preset_bundle() accessors. Everything here is owned by the
// app and only reachable once the GUI is up (the accessors throw before that).
void host_bindings::register_app(py::module_& host)
{
    py::class_<GUI::Plater, std::unique_ptr<GUI::Plater, py::nodelete>>(host, "Plater",
        "The app's project editor: the live project's Model and its saved state. Get it with orca.host.plater().")
        .def("model", static_cast<Model& (GUI::Plater::*)()>(&GUI::Plater::model),
             py::return_value_policy::reference_internal,
             "The live project's Model, the same one orca.host.model() returns.")
        .def("is_project_dirty", &GUI::Plater::is_project_dirty,
             "True when the project has unsaved changes: to its objects and plates, its project settings or its "
             "presets (see is_presets_dirty()).")
        .def("is_presets_dirty", &GUI::Plater::is_presets_dirty,
             "True when any preset has unsaved edits or, for a project opened from or saved to a file, when the "
             "printer, process, filament presets or filament colours differ from the ones it was opened or saved with.")
        .def("inside_snapshot_capture", &GUI::Plater::inside_snapshot_capture,
             "True while the app is inside an edit grouped into a single undo step, during which it takes no further "
             "undo snapshots.")
        .def("project_path", [](GUI::Plater& plater) {
            require_main_thread("project_path");
            return GUI::into_u8(plater.get_project_filename(".3mf"));
        }, "Path of the project's .3mf file, where it was last opened from or saved to; empty while it has never been "
           "saved. UI thread only: from a worker thread, where script_run scripts run, it raises RuntimeError.")
        .def("export_3mf_copy", &export_3mf_copy, py::arg("path"),
             "Write the current project, unsaved changes included, to path as a 3MF copy. The project's "
             "file name and saved state are not changed, and the signed-in account is not written as the designer. "
             "The path must end in .3mf (ValueError otherwise), and writing it goes through the same permission check "
             "as open(path, \"w\"). Raises RuntimeError while the 3D view is not ready yet. UI thread only: from a "
             "worker thread, where script_run scripts run, it raises RuntimeError.")
        .def("open_project", &open_project, py::arg("path"), py::arg("ask_to_save") = true,
             "Open the .3mf project at path in this window, in place of the current project, as File > Open Project "
             "does; the project's own settings are loaded with it. With ask_to_save, a project or preset with unsaved "
             "changes gets the same questions as File > Open Project (save, don't save or cancel); without it, "
             "nothing is asked and a project or preset with unsaved changes is left as it is. Returns True when the "
             "file was opened, and False when the current project is still open: the person cancelled, there were "
             "unsaved changes and ask_to_save is False, or the file could not be loaded before the current project "
             "was closed. Raises RuntimeError when loading fails after the current project was closed. The path must "
             "end in .3mf (ValueError otherwise) and exist (FileNotFoundError otherwise), and reading it goes through "
             "the same permission check as open(path). UI thread only: from a worker thread, where script_run "
             "scripts run, it raises RuntimeError.");

    host.def("plater", &current_plater, py::return_value_policy::reference,
             "The app's Plater, which holds the live project. Raises RuntimeError before the app's main window is up.");
    host.def("model", []() -> Model& {
        return current_plater()->model();
    }, py::return_value_policy::reference,
       "The live project's Model: what the 3D editor shows, owned by the app and changed as the person or tools edit "
       "it. The objects, volumes and instances it hands out are references into it, so fetch them again after the "
       "project changes rather than keeping them. Raises RuntimeError before the app's main window is up.");
    host.def("preset_bundle", &current_preset_bundle, py::return_value_policy::reference,
             "The app's live PresetBundle: every loaded printer, process and filament preset and the ones selected for "
             "the project. Raises RuntimeError while the app is still loading its presets at startup.");
    host.def("app_info", &app_info,
             "The running app: version, build, mode, language, app_config_version (the version that wrote the app config "
             "before this run, empty when there was none), stealth_mode, is_signed_in (Orca Cloud), is_bambu_signed_in (Bambu Cloud), network_plugin_version (empty "
             "when the Bambu network plugin is not loaded) and network_plugin_error (empty unless it failed to load). "
             "UI thread only: from a worker thread, where script_run scripts run, it raises RuntimeError.");
    host.def("gl_info", &gl_info,
             "OpenGL vendor, renderer, version, glsl_version and core_profile of the 3D view; None before it has been created.");
    host.def("selected_printer", &selected_printer,
             "Agent, model_id, connection ('lan' or 'cloud'), online, connected and firmware of the printer selected in the "
             "device list; model_id and firmware are empty for non-Bambu agents. None when none is selected. Print hosts "
             "configured in the printer preset (OctoPrint and the like) are not in the device list. UI thread only: from "
             "a worker thread, where script_run scripts run, it raises RuntimeError.");
}

} // namespace Slic3r
